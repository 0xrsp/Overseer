// ACP events of a harness session (reader thread) → the session: message / thought chunks and tool rows into the
// live accumulator, plan → todos, cost → status, permission requests queued for the worker, files the agent is
// about to edit checkpointed (Changes panel / Rewind).
#include "acct/plan_usage.h"
#include "acct/usage.h"
#include "agent/cost.h"
#include "agent/glob.h"
#include "agent/harness_internal.h"
#include "agent/harness_tasks.h"
#include "zc/json.h"
#include "zc/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 RESULT_MAX = 64 * 1024;          // tool result text kept per row
constexpr u32 DIFF_PREVIEW = 4 * 1024;
constexpr u32 ARGS_MAX = 16 * 1024;
constexpr u32 HARNESS_SUBRUN_MAX = 64;

struct RfdSubCtx {
    AcpStreamState stream;
    Vec<HarnessTool> tools;
    u32 tool_index;
    u32 gen;
    Vec<char> pending_user;
};

void rfd_ctx_free(void* p) {
    if (!p) return;
    RfdSubCtx* x = (RfdSubCtx*)p;
    vec_free(&x->tools);
    vec_free(&x->pending_user);
    free(x);
}

StreamSink live_sink(AgentSession* s) { return accum_sink(s->live); }

const char* kind_name(u8 k) {
    static const char* const NAMES[] = { "other", "read", "edit", "delete", "move", "search", "execute", "think", "fetch", "switch_mode" };
    return k < ARRAY_COUNT(NAMES) ? NAMES[k] : "other";
}

// Closes the open text / thinking block so text after a tool row starts a new block (keeps the order).
void close_text(HarnessConn* c) {
    if (c->stream.open_kind == 0xFF) return;
    StreamEvent ev = {};
    ev.kind = SEV_BLOCK_STOP;
    ev.index = c->stream.open_index;
    const StreamSink sink = live_sink(c->s);
    sink_emit(&sink, &ev);
    c->stream.open_kind = 0xFF;
}

StreamBlock* block_of(StreamAccum* a, u32 index) {
    if (index == ~0u) return nullptr;
    for (u32 i = 0; i < a->count; ++i)
        if (a->blocks[i].index == index) return &a->blocks[i];
    return nullptr;
}

void set_text(Vec<char>* v, const char* s, u32 n) {
    v->count = 0;
    if (n) buf_append(v, s, n);
}

// The accumulator holds STREAM_MAX_BLOCKS blocks: a long turn is committed in pieces. s->lock held; returns the
// committed message (persist after unlocking) or ~0u.
u32 make_room(HarnessConn* c, u32 need) {
    AgentSession* s = c->s;
    StreamAccum* a = s->live;
    if (a->count + need < STREAM_MAX_BLOCKS) return ~0u;
    close_text(c);
    for (u32 i = 0; i < a->count; ++i)      // an unfinished tool's result stays open (committed PF_PARTIAL)
        if (a->blocks[i].kind != PART_TOOL_RESULT) a->blocks[i].open = false;
    const u32 m = accum_commit(a, &s->tr, PROV_HARNESS, c->account);
    accum_free(a);
    accum_init(a);
    a->started = true;
    acp_stream_init(&c->stream);
    c->tool_index = HARNESS_TOOL_INDEX;
    ++c->gen;
    return m;
}

HarnessTool* tool_find(HarnessConn* c, const char* id) {
    for (u32 i = c->tools.count; i-- > 0;)
        if (!strcmp(c->tools.data[i].id, id)) return &c->tools.data[i];
    return nullptr;
}

// Result text: content blocks, diffs (path + a preview of the new text), else the raw output.
void render_result(const AcpToolCall* t, Vec<char>* out) {
    for (u32 i = 0; i < t->content_count && out->count < RESULT_MAX; ++i) {
        const AcpToolContent* tc = &t->content[i];
        if (tc->type == ACP_TC_CONTENT && tc->content.type == ACP_TEXT) {
            buf_append(out, tc->content.text, tc->content.text_len);
            buf_append(out, "\n", 1);
        } else if (tc->type == ACP_TC_DIFF) {
            buf_printf(out, "%s %s\n", tc->old_text ? "Edited" : "Created", tc->path ? tc->path : "");
            u32 n = tc->new_len < DIFF_PREVIEW ? tc->new_len : DIFF_PREVIEW;
            while (n && n < tc->new_len && ((u8)tc->new_text[n] & 0xC0) == 0x80) --n;
            if (n) {
                buf_append(out, "```\n", 4);
                buf_append(out, tc->new_text, n);
                buf_append(out, n < tc->new_len ? "\n[...]\n```\n" : "\n```\n", n < tc->new_len ? 11 : 5);
            }
        } else if (tc->type == ACP_TC_TERMINAL) {
            buf_printf(out, "[terminal %s]\n", tc->terminal_id ? tc->terminal_id : "");
        } else if (tc->type == ACP_TC_CONTENT) {
            buf_printf(out, "[%s content]\n", tc->content.mime && *tc->content.mime ? tc->content.mime : "non-text");
        }
    }
    if (!out->count && t->raw_output && t->raw_output_len) buf_append(out, t->raw_output, t->raw_output_len < RESULT_MAX ? t->raw_output_len : RESULT_MAX);
    if (out->count > RESULT_MAX) out->count = RESULT_MAX;
    while (out->count && out->data[out->count - 1] == '\n') --out->count;
}

// Tool call / update → a PF_SERVER_TOOL call row (+ result row once there is content or a final status).
// s->lock held. Returns a message committed by make_room (or ~0u).
u32 on_tool(HarnessConn* c, const AcpToolCall* t, bool is_new) {
    AgentSession* s = c->s;
    if (!t->id || !*t->id) return ~0u;
    const u32 committed = make_room(c, 2);
    close_text(c);
    StreamAccum* a = s->live;
    HarnessTool* ht = tool_find(c, t->id);
    if (!ht) {
        HarnessTool fresh = {};
        str_copy(fresh.id, sizeof(fresh.id), t->id);
        fresh.call_index = fresh.result_index = ~0u;
        if (!vec_push(&c->tools, fresh)) return committed;
        ht = &c->tools.data[c->tools.count - 1];
        is_new = true;
    }
    if (is_new || (t->name && *t->name)) str_copy(ht->name, sizeof(ht->name), t->name ? t->name : "");
    if (is_new || t->has_title) str_copy(ht->title, sizeof(ht->title), t->title && *t->title ? t->title : ht->name);
    if (is_new || t->has_kind) ht->kind = t->kind;
    if (t->location_count && t->locations[0].path) str_copy(ht->detail, sizeof(ht->detail), t->locations[0].path);
    if (ht->gen != c->gen) ht->call_index = ht->result_index = ~0u;     // rows of an already committed piece
    ht->gen = c->gen;

    StreamBlock* call = block_of(a, ht->call_index);
    if (!call && is_new) {
        StreamEvent ev = {};
        ev.kind = SEV_BLOCK_START;
        ev.part_kind = PART_TOOL_CALL;
        ev.flags = PF_SERVER_TOOL;
        ev.index = c->tool_index++;
        ev.id = ht->id;
        ev.name = ht->title[0] ? ht->title : kind_name(ht->kind);
        const StreamSink sink = live_sink(s);
        sink_emit(&sink, &ev);
        call = block_of(a, ev.index);
        if (call) {
            ht->call_index = ev.index;
            call->open = false;
        }
    }
    if (call) {
        if (t->has_title && t->title && *t->title) str_copy(call->name, sizeof(call->name), t->title);
        if (t->raw_input && t->raw_input_len && t->raw_input_len <= ARGS_MAX) {
            set_text(&call->text, t->raw_input, t->raw_input_len);
        } else if (!call->text.count) {
            Vec<char> args = {};
            JsonWriter w;
            jw_init(&w, &args);
            jw_obj_begin(&w);
            jw_key(&w, "kind");
            jw_str(&w, kind_name(ht->kind));
            if (t->location_count && t->locations[0].path) {
                jw_key(&w, "path");
                jw_str(&w, t->locations[0].path);
            }
            jw_obj_end(&w);
            set_text(&call->text, args.data, args.count);
            vec_free(&args);
        }
    }
    const bool final = t->has_status && (t->status == ACP_TOOL_COMPLETED || t->status == ACP_TOOL_FAILED);
    if (!final && !t->has_content && !(t->raw_output && t->raw_output_len)) return committed;
    Vec<char> text = {};
    render_result(t, &text);
    StreamBlock* res = block_of(a, ht->result_index);
    if (!res && (text.count || final)) {
        StreamEvent ev = {};
        ev.kind = SEV_BLOCK_START;
        ev.part_kind = PART_TOOL_RESULT;
        ev.flags = PF_SERVER_TOOL;
        ev.index = c->tool_index++;
        ev.id = ht->id;
        ev.name = ht->title;
        const StreamSink sink = live_sink(s);
        sink_emit(&sink, &ev);
        res = block_of(a, ev.index);
        if (res) ht->result_index = ev.index;
    }
    if (res) {
        // Open until the agent reports completed / failed: the chat row spins until then, then shows the check.
        if (final) res->open = false;
        if (text.count) set_text(&res->text, text.data, text.count);
        else if (final && !res->text.count) set_text(&res->text, t->status == ACP_TOOL_FAILED ? "Failed" : "Done", t->status == ACP_TOOL_FAILED ? 6 : 4);
        if (t->has_status && t->status == ACP_TOOL_FAILED) res->flags |= PF_ERROR;
    }
    vec_free(&text);

    // Detect subagents / swarm workers and background shell tasks emitted via tool calls (s->lock held).
    const char* raw_in = (t->raw_input && t->raw_input_len) ? t->raw_input : (call && call->text.count ? call->text.data : nullptr);
    const u32 raw_in_len = (t->raw_input && t->raw_input_len) ? t->raw_input_len : (call ? call->text.count : 0);
    const char* res_txt = res && res->text.count ? res->text.data : nullptr;
    const u32 res_len = res ? res->text.count : 0;
    const bool failed = t->has_status && t->status == ACP_TOOL_FAILED;

    auto find_sub = [&](const char* cid) -> SubRun* {
        for (u32 i = 0; i < s->subruns.count; ++i)
            if (!strcmp(s->subruns.data[i]->call_id, cid)) return s->subruns.data[i];
        return nullptr;
    };
    auto create_sub = [&](const char* cid, const char* desc, bool rfd, bool async_launch) -> SubRun* {
        if (s->subruns.count >= HARNESS_SUBRUN_MAX) {
            for (u32 i = 0; i < s->subruns.count; ++i) {
                if (s->subruns.data[i]->state != SUB_RUNNING) {
                    SubRun* old = s->subruns.data[i];
                    if (old->free_ctx && old->ctx) old->free_ctx(old->ctx);
                    if (old->live) { accum_free(old->live); free(old->live); }
                    tr_free(&old->tr);
                    free(old);
                    memmove(&s->subruns.data[i], &s->subruns.data[i + 1], (s->subruns.count - i - 1) * sizeof(SubRun*));
                    --s->subruns.count;
                    break;
                }
            }
        }
        SubRun* r = (SubRun*)calloc(1, sizeof(SubRun));
        if (!r) return nullptr;
        str_copy(r->call_id, sizeof(r->call_id), cid);
        str_copy(r->desc, sizeof(r->desc), desc && desc[0] ? desc : "subagent");
        r->state = SUB_RUNNING;
        r->sess_state = SS_STREAMING;
        r->start_ms = tr_now_ms();
        r->rfd = rfd;
        r->async_launch = async_launch;
        if (!vec_push(&s->subruns, r)) { free(r); return nullptr; }
        return r;
    };

    const char* tname = (t->name && *t->name) ? t->name : ht->name;

    HarnessSubEvent sev;
    if (htask_detect_subagent(tname, ht->title, raw_in, raw_in_len, res_txt, res_len, final, failed, &sev)) {
        const bool is_claude_agent = c->saw_rfd_subagents &&
                                     ((!strcmp(tname, "Agent") || !strcmp(tname, "Task")) ||
                                      !strncmp(ht->title, "Agent", 5) || !strncmp(ht->title, "Task", 4));
        if (sev.action == HSUB_START && !is_claude_agent) {
            const u32 count = sev.name_count > 1 ? sev.name_count : 1;
            for (u32 k = 0; k < count; ++k) {
                char cid[128];
                if (count > 1) snprintf(cid, sizeof(cid), "%.90s:%.32s", ht->id, sev.names[k]);
                else str_copy(cid, sizeof(cid), ht->id);
                const char* label = sev.name_count ? sev.names[k] : sev.desc;
                SubRun* r = find_sub(cid);
                if (!r) {
                    r = create_sub(cid, label, false, sev.async_launch);
                    if (r && sev.prompt[0]) {
                        const u32 m = tr_add_msg(&r->tr, ROLE_USER, PROV_HARNESS, c->account);
                        if (m != ~0u) tr_add_text(&r->tr, m, sev.prompt, (u32)strlen(sev.prompt));
                    }
                }
                if (!r) continue;
                if (sev.async_launch) r->async_launch = true;
                if (sev.agent_id[0]) str_copy(r->agent_id, sizeof(r->agent_id), sev.agent_id);
                else if (sev.name_count && !r->agent_id[0]) str_copy(r->agent_id, sizeof(r->agent_id), sev.names[k]);
                if (final) {
                    if (failed) {
                        r->state = SUB_FAILED;
                        r->end_ms = tr_now_ms();
                        if (res_txt && res_len && r->tr.msgs.count < 2) {
                            const u32 m = tr_add_msg(&r->tr, ROLE_ASSISTANT, PROV_HARNESS, c->account);
                            if (m != ~0u) tr_add_text(&r->tr, m, res_txt, res_len);
                        }
                    } else if (!r->async_launch) {
                        r->state = SUB_DONE;
                        r->end_ms = tr_now_ms();
                        if (res_txt && res_len && r->tr.msgs.count < 2) {
                            const u32 m = tr_add_msg(&r->tr, ROLE_ASSISTANT, PROV_HARNESS, c->account);
                            if (m != ~0u) tr_add_text(&r->tr, m, res_txt, res_len);
                        }
                    }
                }
            }
        } else if (sev.action == HSUB_STOP) {
            const u64 now = tr_now_ms();
            for (u32 k = 0; k < sev.name_count; ++k) {
                for (u32 i = 0; i < s->subruns.count; ++i) {
                    SubRun* r = s->subruns.data[i];
                    if (r->rfd || r->state != SUB_RUNNING) continue;
                    if (!strcmp(r->agent_id, sev.names[k]) || !strcmp(r->desc, sev.names[k])) {
                        r->state = SUB_STOPPED;
                        r->end_ms = now;
                    }
                }
            }
        } else if (sev.action == HSUB_STOP_ALL) {
            const u64 now = tr_now_ms();
            for (u32 i = 0; i < s->subruns.count; ++i) {
                SubRun* r = s->subruns.data[i];
                if (!r->rfd && r->state == SUB_RUNNING) {
                    r->state = SUB_STOPPED;
                    r->end_ms = now;
                }
            }
        }
    }

    HarnessBgEvent bge;
    if (htask_detect_bgjob(tname, ht->title, raw_in, raw_in_len, res_txt, res_len, final, failed, &bge)) {
        AcquireSRWLockExclusive(&s->ext_jobs.lock);
        if (bge.action == HBG_START && (ht->kind == ACP_KIND_EXECUTE || ht->kind == ACP_KIND_OTHER)) {
            ExtBgJob* slot = nullptr;
            for (u32 i = 0; i < EXT_BGJOB_MAX && !slot; ++i) {
                ExtBgJob* e = &s->ext_jobs.jobs[i];
                if (!e->id) continue;
                if (!strcmp(e->call_id, ht->id) || (bge.ext_id[0] && !strcmp(e->ext_id, bge.ext_id))) slot = e;
            }
            if (!slot) {
                for (u32 i = 0; i < EXT_BGJOB_MAX && !slot; ++i)
                    if (!s->ext_jobs.jobs[i].id) slot = &s->ext_jobs.jobs[i];
            }
            if (!slot) {
                for (u32 i = 0; i < EXT_BGJOB_MAX; ++i) {
                    ExtBgJob* e = &s->ext_jobs.jobs[i];
                    if (e->state != BGJ_RUNNING && (!slot || e->end_ms < slot->end_ms)) slot = e;
                }
                if (slot) {
                    vec_free(&slot->fallback_out);
                    *slot = {};
                }
            }
            if (slot) {
                if (!slot->id) {
                    slot->id = EXT_BGJOB_ID_BASE + (++s->ext_jobs.next_id);
                    slot->start_ms = tr_now_ms();
                    slot->state = BGJ_RUNNING;
                    str_copy(slot->call_id, sizeof(slot->call_id), ht->id);
                    if (s->have_cur && s->cur.root) str_copy(slot->cwd, sizeof(slot->cwd), s->cur.root);
                }
                if (bge.ext_id[0]) str_copy(slot->ext_id, sizeof(slot->ext_id), bge.ext_id);
                if (bge.description[0]) str_copy(slot->description, sizeof(slot->description), bge.description);
                if (bge.command[0]) str_copy(slot->command, sizeof(slot->command), bge.command);
                if (bge.log_path[0]) str_copy(slot->log_path, sizeof(slot->log_path), bge.log_path);
                if (res_txt && res_len) {
                    slot->fallback_out.count = 0;
                    buf_append(&slot->fallback_out, res_txt, res_len < RESULT_MAX ? res_len : RESULT_MAX);
                }
                ++s->ext_jobs.gen;
            }
        } else if (bge.action == HBG_KILLED || bge.action == HBG_EXITED) {
            for (u32 i = 0; i < EXT_BGJOB_MAX; ++i) {
                ExtBgJob* e = &s->ext_jobs.jobs[i];
                if (!e->id || e->state != BGJ_RUNNING) continue;
                if (!strcmp(bge.ext_id, "*") || (bge.ext_id[0] && !strcmp(e->ext_id, bge.ext_id))) {
                    e->state = bge.action == HBG_KILLED ? BGJ_KILLED : BGJ_EXITED;
                    e->exit_code = bge.action == HBG_KILLED ? -1 : bge.exit_code;
                    e->end_ms = tr_now_ms();
                    ++s->ext_jobs.gen;
                }
            }
        }
        ReleaseSRWLockExclusive(&s->ext_jobs.lock);
    }
    return committed;
}

void on_plan(HarnessConn* c, const AcpUpdate* u) {
    TodoList* list = &c->s->todos;
    const u32 version = list->version + 1;
    memset(list, 0, sizeof(*list));
    for (u32 i = 0; i < u->plan_count && list->count < TODO_MAX; ++i) {
        TodoItem* it = &list->items[list->count++];
        str_copy(it->content, sizeof(it->content), u->plan[i].content ? u->plan[i].content : "");
        const char* st = u->plan[i].status ? u->plan[i].status : "";
        it->status = !strcmp(st, "completed") ? TODO_COMPLETED : !strcmp(st, "in_progress") ? TODO_IN_PROGRESS : TODO_PENDING;
    }
    list->version = version;
}

// usage_update → context / rate-limit status, and the cumulative session cost's increase into the status (USD
// only). s->lock held. *book_micro: cost to book on the account right away (outside a turn; a turn's cost is
// booked with its message).
void on_usage(HarnessConn* c, const AcpUpdate* u, u64* book_micro) {
    *book_micro = 0;
    SessStatus* st = &c->s->status;
    if (u->has_used) st->ctx_used = u->used;
    if (u->has_size && u->size) st->ctx_size = u->size;
    if (u->rate.has) {
        st->limit_status = u->rate.status;      // AcpLimitStatus and PlanLimitStatus share their values
        str_copy(st->limit_type, sizeof(st->limit_type), u->rate.type);
        st->limit_pct = plan_pct(u->rate.utilization);
        st->limit_resets_ms = u->rate.resets_ms;
    }
    if (!u->currency || strcmp(u->currency, "USD") || !(u->cost >= 0.0) || u->cost > 1e6) return;
    if (u->cost > c->cost_seen) {
        const u64 add = (u64)((u->cost - c->cost_seen) * 1e6 + 0.5);
        st->cost_micro_usd += add;
        if (c->in_turn) c->turn_cost_micro += add;
        else *book_micro = add;
    }
    c->cost_seen = u->cost;
}

// The usage update for the account-wide store (outside s->lock).
void note_plan(HarnessConn* c, const AcpUpdate* u) {
    const u64 now = tr_now_ms();
    if (u->rate.has) {
        PlanRateEvent e = {};
        e.status = u->rate.status;
        str_copy(e.type, sizeof(e.type), u->rate.type);
        e.utilization = u->rate.utilization;
        e.resets_ms = u->rate.resets_ms;
        plan_usage_note_rate(c->account, &e, now);
    }
    const bool usd = u->currency && !strcmp(u->currency, "USD") && u->cost >= 0.0 && u->cost <= 1e6;
    if (u->has_used || u->has_size || usd) plan_usage_note_context(c->account, u->used, u->has_size ? u->size : 0, usd ? u->cost : -1.0, now);
}

// Files a tool is about to change are saved first (once per turn) when they lie inside the session's folders.
void checkpoint_tool(HarnessConn* c, const AcpToolCall* t) {
    AgentSession* s = c->s;
    if (!s->cp_ok || !s->have_cur) return;
    bool edits = t->kind == ACP_KIND_EDIT || t->kind == ACP_KIND_DELETE || t->kind == ACP_KIND_MOVE;
    const char* paths[ACP_MAX_LOCATIONS + ACP_MAX_TOOL_CONTENT];
    u32 n = 0;
    for (u32 i = 0; i < t->content_count; ++i)
        if (t->content[i].type == ACP_TC_DIFF && t->content[i].path) {
            paths[n++] = t->content[i].path;
            edits = true;
        }
    if (!edits) return;
    for (u32 i = 0; i < t->location_count; ++i)
        if (t->locations[i].path) paths[n++] = t->locations[i].path;
    const TurnCopy* tc = &s->cur;
    for (u32 i = 0; i < n; ++i) {
        char abs[1024];
        if (!path_resolve(tc->root, paths[i], abs, sizeof(abs))) continue;
        bool inside = path_inside(abs, tc->root);
        for (u32 r = 0; r < tc->extra_root_count && !inside; ++r) inside = path_inside(abs, tc->extra_roots[r]);
        if (!inside) continue;
        char err[256];
        AcquireSRWLockExclusive(&s->cp_lock);
        cp_before_write(&s->cp, abs, err, sizeof(err));
        ReleaseSRWLockExclusive(&s->cp_lock);
    }
}

void config_changed(HarnessConn* c) {
    if (!c->client || !c->info) return;
    AcpSessionInfo* copy = (AcpSessionInfo*)malloc(sizeof(AcpSessionInfo));
    if (!copy) return;
    AcquireSRWLockShared(&c->lock);
    *copy = *c->info;
    ReleaseSRWLockShared(&c->lock);
    hmodels_store(c->account, c->harness, acp_agent_info(c->client), copy);
    free(copy);
    hconn_note_effort(c);
}

// ---- ACP RFD subagent sessions (s->lock held) ----

SubRun* rfd_find(AgentSession* s, const char* child_id) {
    for (u32 i = 0; i < s->subruns.count; ++i)
        if (!strcmp(s->subruns.data[i]->call_id, child_id)) return s->subruns.data[i];
    return nullptr;
}

RfdSubCtx* rfd_ensure_ctx(SubRun* r) {
    if (!r->ctx) {
        RfdSubCtx* x = (RfdSubCtx*)calloc(1, sizeof(RfdSubCtx));
        if (!x) return nullptr;
        acp_stream_init(&x->stream);
        x->tool_index = HARNESS_TOOL_INDEX;
        r->ctx = x;
        r->free_ctx = rfd_ctx_free;
    }
    if (!r->live) {
        r->live = (StreamAccum*)calloc(1, sizeof(StreamAccum));
        if (r->live) {
            accum_init(r->live);
            r->live->started = true;
        }
    }
    return (RfdSubCtx*)r->ctx;
}

void rfd_flush_user(SubRun* r, u32 account) {
    RfdSubCtx* x = (RfdSubCtx*)r->ctx;
    if (!x || !x->pending_user.count) return;
    const u32 m = tr_add_msg(&r->tr, ROLE_USER, PROV_HARNESS, account);
    if (m != ~0u) tr_add_text(&r->tr, m, x->pending_user.data, x->pending_user.count);
    x->pending_user.count = 0;
}

void rfd_close_text(SubRun* r) {
    RfdSubCtx* x = (RfdSubCtx*)r->ctx;
    if (!x || !r->live || x->stream.open_kind == 0xFF) return;
    StreamEvent ev = {};
    ev.kind = SEV_BLOCK_STOP;
    ev.index = x->stream.open_index;
    const StreamSink sink = accum_sink(r->live);
    sink_emit(&sink, &ev);
    x->stream.open_kind = 0xFF;
}

void rfd_commit_live(SubRun* r, u32 account, bool keep_live) {
    RfdSubCtx* x = (RfdSubCtx*)r->ctx;
    if (!r->live) return;
    rfd_close_text(r);
    for (u32 i = 0; i < r->live->count; ++i)
        if (!keep_live || r->live->blocks[i].kind != PART_TOOL_RESULT) r->live->blocks[i].open = false;
    if (r->live->count) accum_commit(r->live, &r->tr, PROV_HARNESS, account);
    accum_free(r->live);
    if (keep_live) {
        accum_init(r->live);
        r->live->started = true;
        if (x) {
            acp_stream_init(&x->stream);
            x->tool_index = HARNESS_TOOL_INDEX;
            ++x->gen;
        }
    } else {
        free(r->live);
        r->live = nullptr;
    }
}

void rfd_on_subagent_update(HarnessConn* c, const AcpUpdate* u) {
    AgentSession* s = c->s;
    const AcpSubagentUpdate* su = &u->subagent;
    if (!su->child_id || !*su->child_id) return;
    c->saw_rfd_subagents = true;
    SubRun* r = rfd_find(s, su->child_id);
    if (!r) {
        if (s->subruns.count >= HARNESS_SUBRUN_MAX) {
            for (u32 i = 0; i < s->subruns.count; ++i) {
                if (s->subruns.data[i]->state != SUB_RUNNING) {
                    SubRun* old = s->subruns.data[i];
                    if (old->free_ctx && old->ctx) old->free_ctx(old->ctx);
                    if (old->live) { accum_free(old->live); free(old->live); }
                    tr_free(&old->tr);
                    free(old);
                    memmove(&s->subruns.data[i], &s->subruns.data[i + 1], (s->subruns.count - i - 1) * sizeof(SubRun*));
                    --s->subruns.count;
                    break;
                }
            }
        }
        r = (SubRun*)calloc(1, sizeof(SubRun));
        if (!r) return;
        str_copy(r->call_id, sizeof(r->call_id), su->child_id);
        r->state = SUB_RUNNING;
        r->sess_state = SS_STREAMING;
        r->start_ms = tr_now_ms();
        r->rfd = true;
        if (!vec_push(&s->subruns, r)) { free(r); return; }
    }
    const char* label = su->title[0] ? su->title : su->role[0] ? su->role : su->description[0] ? su->description : "";
    if (label[0]) str_copy(r->desc, sizeof(r->desc), label);
    else if (!r->desc[0]) str_copy(r->desc, sizeof(r->desc), "subagent");
    if (!su->has_state) return;
    if (su->state == ACP_SUB_RUNNING || su->state == ACP_SUB_REQUIRES_ACTION) {
        r->state = SUB_RUNNING;
        r->sess_state = su->state == ACP_SUB_REQUIRES_ACTION ? SS_PERMISSION : SS_STREAMING;
        r->end_ms = 0;
        rfd_ensure_ctx(r);
    } else if (su->state == ACP_SUB_IDLE || su->state == ACP_SUB_UNKNOWN) {
        rfd_flush_user(r, c->account);
        rfd_commit_live(r, c->account, false);
        r->end_ms = tr_now_ms();
        if (!strcmp(su->stop_reason, "error")) {
            r->state = SUB_FAILED;
            if (su->error && su->error[0]) {
                const u32 m = tr_add_msg(&r->tr, ROLE_ASSISTANT, PROV_HARNESS, c->account);
                if (m != ~0u) tr_add_text(&r->tr, m, su->error, (u32)strlen(su->error));
            }
        } else if (!strcmp(su->stop_reason, "cancelled")) {
            r->state = SUB_STOPPED;
        } else {
            r->state = SUB_DONE;
        }
        r->sess_state = SS_IDLE;
    }
}

void rfd_on_child_tool(HarnessConn* c, SubRun* r, const AcpToolCall* t, bool is_new) {
    if (!t->id || !*t->id) return;
    RfdSubCtx* x = rfd_ensure_ctx(r);
    if (!x || !r->live) return;
    rfd_flush_user(r, c->account);
    if (r->live->count + 2 >= STREAM_MAX_BLOCKS) rfd_commit_live(r, c->account, true);
    rfd_close_text(r);
    StreamAccum* a = r->live;
    HarnessTool* ht = nullptr;
    for (u32 i = x->tools.count; i-- > 0;)
        if (!strcmp(x->tools.data[i].id, t->id)) { ht = &x->tools.data[i]; break; }
    if (!ht) {
        HarnessTool fresh = {};
        str_copy(fresh.id, sizeof(fresh.id), t->id);
        fresh.call_index = fresh.result_index = ~0u;
        if (!vec_push(&x->tools, fresh)) return;
        ht = &x->tools.data[x->tools.count - 1];
        is_new = true;
    }
    if (is_new || (t->name && *t->name)) str_copy(ht->name, sizeof(ht->name), t->name ? t->name : "");
    if (is_new || t->has_title) str_copy(ht->title, sizeof(ht->title), t->title && *t->title ? t->title : ht->name);
    if (is_new || t->has_kind) ht->kind = t->kind;
    if (ht->gen != x->gen) ht->call_index = ht->result_index = ~0u;
    ht->gen = x->gen;
    StreamBlock* call = block_of(a, ht->call_index);
    if (!call && is_new) {
        StreamEvent ev = {};
        ev.kind = SEV_BLOCK_START;
        ev.part_kind = PART_TOOL_CALL;
        ev.flags = PF_SERVER_TOOL;
        ev.index = x->tool_index++;
        ev.id = ht->id;
        ev.name = ht->title[0] ? ht->title : kind_name(ht->kind);
        const StreamSink sink = accum_sink(a);
        sink_emit(&sink, &ev);
        call = block_of(a, ev.index);
        if (call) { ht->call_index = ev.index; call->open = false; }
    }
    if (call) {
        if (t->has_title && t->title && *t->title) str_copy(call->name, sizeof(call->name), t->title);
        if (t->raw_input && t->raw_input_len && t->raw_input_len <= ARGS_MAX) set_text(&call->text, t->raw_input, t->raw_input_len);
    }
    const bool final = t->has_status && (t->status == ACP_TOOL_COMPLETED || t->status == ACP_TOOL_FAILED);
    if (!final && !t->has_content && !(t->raw_output && t->raw_output_len)) return;
    Vec<char> text = {};
    render_result(t, &text);
    StreamBlock* res = block_of(a, ht->result_index);
    if (!res && (text.count || final)) {
        StreamEvent ev = {};
        ev.kind = SEV_BLOCK_START;
        ev.part_kind = PART_TOOL_RESULT;
        ev.flags = PF_SERVER_TOOL;
        ev.index = x->tool_index++;
        ev.id = ht->id;
        ev.name = ht->title;
        const StreamSink sink = accum_sink(a);
        sink_emit(&sink, &ev);
        res = block_of(a, ev.index);
        if (res) ht->result_index = ev.index;
    }
    if (res) {
        if (final) res->open = false;
        if (text.count) set_text(&res->text, text.data, text.count);
        else if (final && !res->text.count) set_text(&res->text, t->status == ACP_TOOL_FAILED ? "Failed" : "Done", t->status == ACP_TOOL_FAILED ? 6 : 4);
        if (t->has_status && t->status == ACP_TOOL_FAILED) res->flags |= PF_ERROR;
    }
    vec_free(&text);
}

void rfd_on_child_update(HarnessConn* c, SubRun* r, const AcpUpdate* u) {
    RfdSubCtx* x = rfd_ensure_ctx(r);
    if (!x) return;
    if (u->kind == ACP_UPD_USER_CHUNK) {
        if (u->content.type == ACP_TEXT && u->content.text_len && x->pending_user.count < RESULT_MAX)
            buf_append(&x->pending_user, u->content.text, u->content.text_len);
    } else if (u->kind == ACP_UPD_AGENT_CHUNK || u->kind == ACP_UPD_THOUGHT_CHUNK) {
        rfd_flush_user(r, c->account);
        if (r->live) {
            if (r->live->count + 1 >= STREAM_MAX_BLOCKS) rfd_commit_live(r, c->account, true);
            const StreamSink sink = accum_sink(r->live);
            acp_update_to_stream(&x->stream, u, &sink);
            r->sess_state = SS_STREAMING;
        }
    } else if (u->kind == ACP_UPD_TOOL_CALL || u->kind == ACP_UPD_TOOL_CALL_UPDATE) {
        rfd_on_child_tool(c, r, &u->tool, u->kind == ACP_UPD_TOOL_CALL);
        r->sess_state = SS_TOOLS;
    }
}

void check_bg_notification(AgentSession* s, const AcpUpdate* u) {
    if (u->content.type != ACP_TEXT || !u->content.text_len) return;
    HarnessBgEvent bge;
    if (!htask_detect_notification(u->content.text, u->content.text_len, &bge) || !bge.ext_id[0]) return;
    AcquireSRWLockExclusive(&s->ext_jobs.lock);
    for (u32 i = 0; i < EXT_BGJOB_MAX; ++i) {
        ExtBgJob* e = &s->ext_jobs.jobs[i];
        if (!e->id || e->state != BGJ_RUNNING || strcmp(e->ext_id, bge.ext_id)) continue;
        e->state = bge.action == HBG_KILLED ? BGJ_KILLED : BGJ_EXITED;
        e->exit_code = bge.action == HBG_KILLED ? -1 : bge.exit_code;
        e->end_ms = tr_now_ms();
        ++s->ext_jobs.gen;
    }
    ReleaseSRWLockExclusive(&s->ext_jobs.lock);
}

void ev_update(void* user, const AcpUpdate* u) {
    HarnessConn* c = (HarnessConn*)user;
    AgentSession* s = c->s;
    const bool is_root = !u->session_id || !c->sid[0] || !strcmp(u->session_id, c->sid);
    if (!c->loading) loop_touch(s);     // the agent's own work between turns too (a background task reporting back)

    // RFD subagent announcements (on root or nested child session) and child session stream updates.
    if (u->kind == ACP_UPD_SUBAGENT) {
        if (c->loading) return;
        AcquireSRWLockExclusive(&s->lock);
        rfd_on_subagent_update(c, u);
        ReleaseSRWLockExclusive(&s->lock);
        loop_wake(s, true);
        return;
    }
    if (!is_root) {
        if (c->loading) return;
        if (u->kind == ACP_UPD_TOOL_CALL || u->kind == ACP_UPD_TOOL_CALL_UPDATE) checkpoint_tool(c, &u->tool);
        bool handled = false;
        AcquireSRWLockExclusive(&s->lock);
        if (SubRun* child = rfd_find(s, u->session_id)) {
            rfd_on_child_update(c, child, u);
            handled = true;
        }
        ReleaseSRWLockExclusive(&s->lock);
        if (handled) loop_wake(s, false);
        return;
    }

    if (u->kind == ACP_UPD_CONFIG || u->kind == ACP_UPD_MODE) {
        AcquireSRWLockExclusive(&c->lock);
        const bool have = c->info != nullptr;
        if (have && u->kind == ACP_UPD_CONFIG && u->config) {
            c->info->config = *u->config;
            c->info->has_config = true;
        } else if (have && u->kind == ACP_UPD_MODE && u->mode_id) {
            str_copy(c->info->modes.current, sizeof(c->info->modes.current), u->mode_id);
        }
        ReleaseSRWLockExclusive(&c->lock);
        if (have && !c->loading) config_changed(c);
        return;
    }
    if (u->kind == ACP_UPD_TOOL_CALL || u->kind == ACP_UPD_TOOL_CALL_UPDATE) {
        AcquireSRWLockShared(&s->lock);
        const bool live = c->in_turn && !c->loading;
        ReleaseSRWLockShared(&s->lock);
        if (live) checkpoint_tool(c, &u->tool);
    }
    if (u->kind == ACP_UPD_USAGE) {     // also between turns (the agent's own turns, late rate-limit events)
        if (c->loading) return;
        u64 book = 0;
        AcquireSRWLockExclusive(&s->lock);
        on_usage(c, u, &book);
        ReleaseSRWLockExclusive(&s->lock);
        note_plan(c, u);
        if (book) {
            const Usage none = {};
            usage_add(c->account, &none, book);
        }
        loop_wake(s, false);
        return;
    }
    if (!c->loading && (u->kind == ACP_UPD_USER_CHUNK || u->kind == ACP_UPD_AGENT_CHUNK))
        check_bg_notification(s, u);
    u32 committed = ~0u;
    AcquireSRWLockExclusive(&s->lock);
    if (c->in_turn && !c->loading) {
        switch (u->kind) {
            case ACP_UPD_AGENT_CHUNK:
            case ACP_UPD_THOUGHT_CHUNK: {
                committed = make_room(c, 1);
                const StreamSink sink = live_sink(s);
                acp_update_to_stream(&c->stream, u, &sink);
                break;
            }
            case ACP_UPD_TOOL_CALL: committed = on_tool(c, &u->tool, true); break;
            case ACP_UPD_TOOL_CALL_UPDATE: committed = on_tool(c, &u->tool, false); break;
            case ACP_UPD_PLAN: on_plan(c, u); break;
            default: break;
        }
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (committed != ~0u) loop_persist(s, committed);
    loop_wake(s, committed != ~0u);
}

void ev_permission(void* user, const AcpPermissionRequest* req) {
    HarnessConn* c = (HarnessConn*)user;
    loop_touch(c->s);
    checkpoint_tool(c, &req->tool);
    HarnessPerm p = {};
    p.token = req->token;
    p.req = *req;
    p.req.session_id = nullptr;
    p.req.tool = {};
    str_copy(p.tool_id, sizeof(p.tool_id), req->tool.id ? req->tool.id : "");
    str_copy(p.title, sizeof(p.title), req->tool.title && *req->tool.title ? req->tool.title : req->tool.name ? req->tool.name : "");
    // The update may carry only the id: the row's title / kind from the tool call seen before.
    AcquireSRWLockShared(&c->s->lock);
    const HarnessTool* ht = p.tool_id[0] ? tool_find(c, p.tool_id) : nullptr;
    if (ht && !p.title[0]) str_copy(p.title, sizeof(p.title), ht->title);
    const u8 kind = req->tool.has_kind || !ht ? req->tool.kind : ht->kind;
    if (req->tool.location_count && req->tool.locations[0].path) str_copy(p.detail, sizeof(p.detail), req->tool.locations[0].path);
    else if (req->tool.raw_input) snprintf(p.detail, sizeof(p.detail), "%.*s", (int)(req->tool.raw_input_len < 500 ? req->tool.raw_input_len : 500), req->tool.raw_input);
    else if (ht) str_copy(p.detail, sizeof(p.detail), ht->detail);
    ReleaseSRWLockShared(&c->s->lock);
    str_copy(p.kind, sizeof(p.kind), kind_name(kind));
    bool queued = false;
    AcquireSRWLockExclusive(&c->lock);
    if (c->perm_count < HARNESS_PERM_QUEUE) {
        c->perms[c->perm_count++] = p;
        queued = true;
    }
    ReleaseSRWLockExclusive(&c->lock);
    if (queued) SetEvent(c->perm_ev);
    else acp_permission_respond(c->client, req->token, nullptr);
}

void ev_permission_cancelled(void* user, u64 token) {
    HarnessConn* c = (HarnessConn*)user;
    AcquireSRWLockExclusive(&c->lock);
    for (u32 i = 0; i < c->perm_count; ++i)
        if (c->perms[i].token == token) {
            memmove(&c->perms[i], &c->perms[i + 1], (c->perm_count - i - 1) * sizeof(HarnessPerm));
            --c->perm_count;
            break;
        }
    const bool showing = c->perm_showing == token;
    ReleaseSRWLockExclusive(&c->lock);
    if (showing) hevents_withdraw_prompt(c->s);
}

void ev_closed(void* user, const char* why) {
    HarnessConn* c = (HarnessConn*)user;
    AcquireSRWLockExclusive(&c->lock);
    str_copy(c->closed_why, sizeof(c->closed_why), why ? why : "the agent exited");
    c->closed = true;
    ReleaseSRWLockExclusive(&c->lock);
    AgentSession* s = c->s;
    const u64 now = tr_now_ms();
    AcquireSRWLockExclusive(&s->lock);
    for (u32 i = 0; i < s->subruns.count; ++i) {
        SubRun* r = s->subruns.data[i];
        if (r->state != SUB_RUNNING) continue;
        rfd_flush_user(r, c->account);
        rfd_commit_live(r, c->account, false);
        r->state = SUB_STOPPED;
        r->sess_state = SS_IDLE;
        r->end_ms = now;
    }
    ReleaseSRWLockExclusive(&s->lock);
    hevents_ext_jobs_killed(s, now);
    loop_wake(s, true);
}

bool ev_may_write(void* user) {
    AgentSession* s = ((HarnessConn*)user)->s;
    AcquireSRWLockShared(&s->lock);
    const bool plan = s->settings.mode == PERM_PLAN;
    ReleaseSRWLockShared(&s->lock);
    return !plan;
}

}  // namespace

void hevents_ext_jobs_killed(AgentSession* s, u64 now) {
    AcquireSRWLockExclusive(&s->ext_jobs.lock);
    for (u32 i = 0; i < EXT_BGJOB_MAX; ++i) {
        ExtBgJob* e = &s->ext_jobs.jobs[i];
        if (!e->id || e->state != BGJ_RUNNING) continue;
        e->state = BGJ_KILLED;
        e->exit_code = -1;
        e->end_ms = now;
        ++s->ext_jobs.gen;
    }
    ReleaseSRWLockExclusive(&s->ext_jobs.lock);
}

AcpEvents hevents_make(HarnessConn* c) {
    AcpEvents e = {};
    e.user = c;
    e.on_update = ev_update;
    e.on_permission = ev_permission;
    e.on_permission_cancelled = ev_permission_cancelled;
    e.on_closed = ev_closed;
    e.may_write = ev_may_write;
    return e;
}

void hevents_turn_begin(HarnessConn* c) {
    AgentSession* s = c->s;
    if (s->cp_ok) {
        AcquireSRWLockExclusive(&s->cp_lock);
        cp_begin_turn(&s->cp, turn_user_count(&s->tr, s->tr.msgs.count) + 1);
        ReleaseSRWLockExclusive(&s->cp_lock);
    }
    loop_live_reset(s);
    AcquireSRWLockExclusive(&c->lock);
    c->turn_usage = {};
    ReleaseSRWLockExclusive(&c->lock);
    AcquireSRWLockExclusive(&s->lock);
    c->in_turn = true;
    c->turn_cost_micro = 0;
    c->tools.count = 0;
    c->tool_index = HARNESS_TOOL_INDEX;
    ++c->gen;
    acp_stream_init(&c->stream);
    ReleaseSRWLockExclusive(&s->lock);
}

void hevents_turn_end(HarnessConn* c) {
    AcquireSRWLockExclusive(&c->s->lock);
    c->in_turn = false;
    ReleaseSRWLockExclusive(&c->s->lock);
}

bool hevents_take_perm(HarnessConn* c, HarnessPerm* out) {
    AcquireSRWLockExclusive(&c->lock);
    const bool got = c->perm_count > 0;
    if (got) {
        *out = c->perms[0];
        memmove(&c->perms[0], &c->perms[1], (c->perm_count - 1) * sizeof(HarnessPerm));
        --c->perm_count;
        c->perm_showing = out->token;
    }
    ReleaseSRWLockExclusive(&c->lock);
    return got;
}

void hevents_withdraw_prompt(AgentSession* s) {
    AcquireSRWLockExclusive(&s->lock);
    if (s->status.state == SS_PERMISSION && !s->answered) {
        s->perm_answer = PANS_DENY;
        s->deny_msg[0] = 0;
        s->answered = true;
        SetEvent(s->answer_ev);
    }
    ReleaseSRWLockExclusive(&s->lock);
}

void hevents_notice(HarnessConn* c, const char* text) {
    if (!text || !*text) return;
    AgentSession* s = c->s;
    AcquireSRWLockExclusive(&s->lock);
    const u32 committed = make_room(c, 1);
    close_text(c);
    StreamEvent ev = {};
    ev.kind = SEV_BLOCK_START;
    ev.part_kind = PART_NOTICE;
    ev.index = c->tool_index++;
    const StreamSink sink = live_sink(s);
    sink_emit(&sink, &ev);
    ev.kind = SEV_DELTA;
    ev.text = text;
    ev.len = (u32)strlen(text);
    sink_emit(&sink, &ev);
    ev.kind = SEV_BLOCK_STOP;
    sink_emit(&sink, &ev);
    ReleaseSRWLockExclusive(&s->lock);
    if (committed != ~0u) loop_persist(s, committed);
    loop_wake(s, true);
}

u32 hevents_commit(HarnessConn* c, const char* model, u8 stop, u8 effort) {
    AgentSession* s = c->s;
    AcquireSRWLockShared(&c->lock);
    const AcpTurnUsage tu = c->turn_usage;
    ReleaseSRWLockShared(&c->lock);
    Usage used = {};
    if (tu.has) {
        used.input = tu.input;
        used.output = tu.output;
        used.cache_read = tu.cache_read;
        used.cache_write = tu.cache_write;
    }
    AcquireSRWLockExclusive(&s->lock);
    StreamAccum* a = s->live;
    close_text(c);
    if (stop != STOP_ERROR && stop != STOP_CANCELLED)      // a turn that ended normally ended its tools too
        for (u32 i = 0; i < a->count; ++i) a->blocks[i].open = false;
    a->stop = stop;
    if (!a->model[0] && model) str_copy(a->model, sizeof(a->model), model);
    a->usage = used;
    // A turn that ended normally is committed even without output (its stop reason shows); a failed / cancelled
    // one only when something streamed.
    const bool keep = a->count || (stop != STOP_ERROR && stop != STOP_CANCELLED);
    const u32 m = keep ? accum_commit(a, &s->tr, PROV_HARNESS, c->account) : ~0u;
    if (m != ~0u) s->tr.msgs.data[m].effort = effort;
    usage_accumulate(&s->status.usage_total, &used);
    const u64 cost = c->turn_cost_micro;
    c->turn_cost_micro = 0;
    accum_free(a);
    s->live_active = false;
    c->in_turn = false;
    // Tool-call-detected (non-RFD) subagents have no separate completion channel after a turn ends: finalize them so
    // they don't stay stuck running once the parent turn is idle. RFD subagents keep their own lifecycle.
    const u64 now = tr_now_ms();
    const u8 end_state = stop == STOP_CANCELLED ? (u8)SUB_STOPPED : stop == STOP_ERROR ? (u8)SUB_FAILED : (u8)SUB_DONE;
    for (u32 i = 0; i < s->subruns.count; ++i) {
        SubRun* r = s->subruns.data[i];
        if (!r->rfd && r->state == SUB_RUNNING) {
            r->state = end_state;
            r->sess_state = SS_IDLE;
            r->end_ms = now;
        }
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (m != ~0u) loop_persist(s, m);
    if (tu.has || cost) usage_add(c->account, &used, cost);
    loop_wake(s, true);
    return m;
}
