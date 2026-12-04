// ACP events of a harness session (reader thread) → the session: message / thought chunks and tool rows into the
// live accumulator, plan → todos, cost → status, permission requests queued for the worker, files the agent is
// about to edit checkpointed (Changes panel / Rewind).
#include "acct/usage.h"
#include "agent/glob.h"
#include "agent/harness_internal.h"
#include "core/json.h"
#include "core/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 RESULT_MAX = 64 * 1024;          // tool result text kept per row
constexpr u32 DIFF_PREVIEW = 4 * 1024;
constexpr u32 ARGS_MAX = 16 * 1024;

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
    for (u32 i = 0; i < a->count; ++i) a->blocks[i].open = false;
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
    if (is_new || t->has_title) str_copy(ht->title, sizeof(ht->title), t->title && *t->title ? t->title : t->name ? t->name : "");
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
        if (res) {
            ht->result_index = ev.index;
            res->open = false;
        }
    }
    if (res) {
        if (text.count) set_text(&res->text, text.data, text.count);
        else if (final && !res->text.count) set_text(&res->text, t->status == ACP_TOOL_FAILED ? "Failed" : "Done", t->status == ACP_TOOL_FAILED ? 6 : 4);
        if (t->has_status && t->status == ACP_TOOL_FAILED) res->flags |= PF_ERROR;
    }
    vec_free(&text);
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

// Cumulative session cost → the status / usage totals get the increase (USD only).
void on_usage(HarnessConn* c, const AcpUpdate* u, u64* add_micro) {
    *add_micro = 0;
    if (!u->currency || strcmp(u->currency, "USD") || !(u->cost >= 0.0) || u->cost > 1e6) return;
    if (u->cost > c->cost_seen) {
        *add_micro = (u64)((u->cost - c->cost_seen) * 1e6 + 0.5);
        c->s->status.cost_micro_usd += *add_micro;
    }
    c->cost_seen = u->cost;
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
}

void ev_update(void* user, const AcpUpdate* u) {
    HarnessConn* c = (HarnessConn*)user;
    AgentSession* s = c->s;
    if (u->session_id && c->sid[0] && strcmp(u->session_id, c->sid)) return;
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
    u32 committed = ~0u;
    u64 cost = 0;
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
            case ACP_UPD_USAGE: on_usage(c, u, &cost); break;
            default: break;
        }
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (committed != ~0u) loop_persist(s, committed);
    if (cost) {
        const Usage none = {};
        usage_add(c->account, &none, cost);
    }
    loop_wake(s, committed != ~0u);
}

void ev_permission(void* user, const AcpPermissionRequest* req) {
    HarnessConn* c = (HarnessConn*)user;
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
}

}  // namespace

AcpEvents hevents_make(HarnessConn* c) {
    AcpEvents e = {};
    e.user = c;
    e.on_update = ev_update;
    e.on_permission = ev_permission;
    e.on_permission_cancelled = ev_permission_cancelled;
    e.on_closed = ev_closed;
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
    AcquireSRWLockExclusive(&s->lock);
    c->in_turn = true;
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

u32 hevents_commit(HarnessConn* c, const char* model, u8 stop) {
    AgentSession* s = c->s;
    AcquireSRWLockExclusive(&s->lock);
    StreamAccum* a = s->live;
    close_text(c);
    a->stop = stop;
    if (!a->model[0] && model) str_copy(a->model, sizeof(a->model), model);
    // A turn that ended normally is committed even without output (its stop reason shows); a failed / cancelled
    // one only when something streamed.
    const bool keep = a->count || (stop != STOP_ERROR && stop != STOP_CANCELLED);
    const u32 m = keep ? accum_commit(a, &s->tr, PROV_HARNESS, c->account) : ~0u;
    accum_free(a);
    s->live_active = false;
    c->in_turn = false;
    ReleaseSRWLockExclusive(&s->lock);
    if (m != ~0u) loop_persist(s, m);
    loop_wake(s, true);
    return m;
}
