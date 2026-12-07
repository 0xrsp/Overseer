// AgentSession lifetime, reading and the UI-thread actions (agent/session.h). The worker is in loop*.cpp.
#include "agent/compact.h"
#include "agent/cost.h"
#include "agent/fsutil.h"
#include "agent/loop_files.h"
#include "agent/loop_internal.h"
#include "agent/account_auth.h"
#include "agent/harness.h"
#include "agent/harness_models.h"
#include "agent/replay.h"
#include "agent/title.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "zc/http.h"
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void (*s_wake)();
static constexpr u32 ANSWER_MAX = 64 * 1024;
static constexpr u64 RELEASE_RETRY_MS = 5 * 60 * 1000;     // an agent kept for its background shells is asked again

void agent_set_wake(void (*fn)()) { s_wake = fn; }

// ---- shared with the loop ----

void loop_wake(AgentSession* s, bool force) {
    void (*fn)() = s_wake;
    if (!fn) return;
    const i64 now = (i64)(timer_now() * 1e6);
    if (!force && now - s->last_wake_us.load() < 16667) {
        s->wake_pending = true;
        return;
    }
    s->last_wake_us = now;
    s->wake_pending = false;
    fn();
}

void loop_wake_flush(AgentSession* s) {
    if (s->wake_pending.exchange(false)) loop_wake(s, true);
}

void loop_set_state(AgentSession* s, u8 state) {
    AcquireSRWLockExclusive(&s->lock);
    s->status.state = state;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
}

void loop_fail(AgentSession* s, const char* msg) {
    AcquireSRWLockExclusive(&s->lock);
    s->status.state = SS_ERROR;
    str_copy(s->status.error, sizeof(s->status.error), msg);
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
}

void loop_persist(AgentSession* s, u32 m) {
    if (s->ephemeral) return;
    EnterCriticalSection(&s->io_cs);
    session_append(&s->header, &s->tr, m);
    LeaveCriticalSection(&s->io_cs);
}

void loop_persist_all(AgentSession* s) {
    if (s->ephemeral) return;
    EnterCriticalSection(&s->io_cs);
    if (session_rewrite(&s->header, &s->tr, s->tr.msgs.count)) s->header_dirty = false;
    LeaveCriticalSection(&s->io_cs);
}

void loop_auto_title(AgentSession* s) {
    if (s->ephemeral || s->header.title[0]) return;
    const Transcript* t = &s->tr;
    // The first typed text; a prompt of attachments only is titled by the first one's name.
    const char* text = nullptr;
    const char* attached = nullptr;
    for (u32 m = 0; m < t->msgs.count && !text; ++m) {
        if (t->msgs.data[m].role != ROLE_USER) continue;
        for (u32 i = 0; i < t->msgs.data[m].part_count && !text; ++i) {
            const Part* p = tr_part(t, m, i);
            const bool media = p->kind == PART_IMAGE || p->kind == PART_DOCUMENT;
            if ((p->kind == PART_TEXT || media) && p->name && !attached) attached = tr_s(t, p->name);
            else if (p->kind == PART_TEXT && p->text && !p->name) text = tr_s(t, p->text);
        }
    }
    char title[TITLE_CHARS_MAX * 4 + 8];
    if (!title_from_prompt(text, title, sizeof(title)) && !title_from_prompt(attached, title, sizeof(title))) return;
    AcquireSRWLockExclusive(&s->lock);
    str_copy(s->header.title, sizeof(s->header.title), title);
    ReleaseSRWLockExclusive(&s->lock);
    EnterCriticalSection(&s->io_cs);
    session_set_title(s->header.project, s->header.id, title);
    LeaveCriticalSection(&s->io_cs);
    loop_wake(s, true);
}

// The todo list a compaction marker kept (message m), run through todo_write. False when it has none.
static bool marker_todos(const Transcript* t, u32 m, const ToolDef* d, TodoList* list) {
    JsonDoc doc = {};
    bool found = false;
    if (compact_marker_parse(t, m, &doc)) {
        const u32 arr = json_get(&doc, 0, "todos");
        if (json_kind(&doc, arr) == JSON_ARRAY) {
            Vec<char> args = {};
            JsonWriter w;
            jw_init(&w, &args);
            jw_obj_begin(&w);
            jw_key(&w, "todos");
            jw_arr_begin(&w);
            for (u32 n = doc.nodes.data[arr].first; n != JSON_NONE; n = doc.nodes.data[n].next) {
                if (json_kind(&doc, n) != JSON_OBJECT) continue;
                jw_obj_begin(&w);
                jw_key(&w, "content");
                jw_str(&w, json_str(&doc, json_get(&doc, n, "content")));
                jw_key(&w, "status");
                jw_str(&w, json_str(&doc, json_get(&doc, n, "status")));
                jw_obj_end(&w);
            }
            jw_arr_end(&w);
            jw_obj_end(&w);
            ToolCtx ctx = {};
            ctx.todos = list;
            ToolResult r = {};
            tool_run(d, &ctx, args.data, args.count, &r);
            found = !r.is_error;
            tool_result_free(&r);
            vec_free(&args);
        }
    }
    json_free(&doc);
    return found;
}

void loop_rebuild_todos(AgentSession* s) {
    const Transcript* t = &s->tr;
    const ToolDef* d = tool_find("todo_write");
    TodoList* list = (TodoList*)calloc(1, sizeof(TodoList));
    if (!list) return;
    for (u32 m = t->msgs.count; d && m-- > 0;) {
        if (t->msgs.data[m].role != ROLE_ASSISTANT) {
            if (marker_todos(t, m, d, list)) break;     // the list as of a compaction
            continue;
        }
        bool found = false;
        for (u32 i = t->msgs.data[m].part_count; i-- > 0 && !found;) {
            const Part* p = tr_part(t, m, i);
            if (p->kind != PART_TOOL_CALL || (p->flags & PF_SERVER_TOOL) || strcmp(tr_s(t, p->name), "todo_write")) continue;
            ToolCtx ctx = {};
            ctx.todos = list;
            ToolResult r = {};
            const char* args = tr_s(t, p->args);
            tool_run(d, &ctx, args, (u32)strlen(args), &r);
            found = !r.is_error;
            tool_result_free(&r);
        }
        if (found) break;
    }
    AcquireSRWLockExclusive(&s->lock);
    list->version = s->todos.version + 1;
    s->todos = *list;
    ReleaseSRWLockExclusive(&s->lock);
    free(list);
}

// ---- lifetime ----

AgentSession* loop_session_alloc() {
    AgentSession* s = (AgentSession*)calloc(1, sizeof(AgentSession));
    if (!s) return nullptr;
    s->live = (StreamAccum*)calloc(1, sizeof(StreamAccum));
    s->cancel_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    s->answer_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!s->live || !s->cancel_ev || !s->answer_ev) {
        if (s->cancel_ev) CloseHandle(s->cancel_ev);
        if (s->answer_ev) CloseHandle(s->answer_ev);
        free(s->live);
        free(s);
        return nullptr;
    }
    s->req_effort = EFF_DEFAULT;
    s->active_ms = GetTickCount64();
    InitializeSRWLock(&s->lock);
    InitializeSRWLock(&s->cp_lock);
    InitializeSRWLock(&s->ext_jobs.lock);
    InitializeCriticalSection(&s->call_cs);
    InitializeCriticalSection(&s->io_cs);
    InitializeCriticalSection(&s->ask_cs);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    s->rng = (u64)q.QuadPart * 0x9E3779B97F4A7C15ull | 1;
    u8 rnd[16];
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
        for (u32 i = 0; i < 16; ++i) rnd[i] = (u8)((s->rng * (0x9E3779B97F4A7C15ull + i)) >> 56);
    for (u32 i = 0; i < 16; ++i) snprintf(s->token + i * 2, 3, "%02x", rnd[i]);
    return s;
}

void loop_session_free(AgentSession* s) {
    bgjobs_free(&s->jobs);      // first: a job's exit callback may still look at the session
    prwatch_free(&s->prs);      // the same for a CI poll
    if (s->mcp && !s->parent) mcp_hub_tools_release(s->mcp);
    s->mcp = nullptr;
    for (u32 i = 0; i < s->subruns.count; ++i) {
        SubRun* r = s->subruns.data[i];
        if (r->free_ctx && r->ctx) r->free_ctx(r->ctx);
        if (r->live) {
            accum_free(r->live);
            free(r->live);
        }
        tr_free(&r->tr);
        free(r);
    }
    vec_free(&s->subruns);
    for (u32 i = 0; i < EXT_BGJOB_MAX; ++i) vec_free(&s->ext_jobs.jobs[i].fallback_out);
    vec_free(&s->ro_buf);
    vec_free(&s->ro_roots);
    DeleteCriticalSection(&s->ask_cs);
    for (u32 i = 0; i < s->queue.count; ++i) pending_free(s->queue.data[i]);
    vec_free(&s->queue);
    if (s->have_cur) turn_free(&s->cur);
    if (s->have_notify_ctx) turn_free(&s->notify_ctx);
    if (s->cp_ok) cp_close(&s->cp);
    tr_free(&s->tr);
    accum_free(s->live);
    free(s->live);
    vec_free(&s->answer_text);
    vec_free(&s->xask.answer);
    vec_free(&s->sys_cached);
    vec_free(&s->sys_rest);
    vec_free(&s->sys_dynamic);
    vec_free(&s->seen_rest);
    DeleteCriticalSection(&s->call_cs);
    DeleteCriticalSection(&s->io_cs);
    CloseHandle(s->cancel_ev);
    CloseHandle(s->answer_ev);
    if (s->thread) CloseHandle(s->thread);
    free(s);
}

static bool enqueue(AgentSession* s, PendingMsg* pm);

// Something the agent should hear about happened while nobody may be talking to it (any thread, no lock held): a
// PM_NOTIFY item starts a turn when the session is idle (mid-turn, a background shell's report goes after the next
// tool results first and the item then finds nothing left to tell).
static void notify_agent(AgentSession* s) {
    AcquireSRWLockShared(&s->lock);
    const bool closing = s->closing;
    ReleaseSRWLockShared(&s->lock);
    if (closing) return;
    if (PendingMsg* pm = (PendingMsg*)calloc(1, sizeof(PendingMsg))) {
        pm->kind = PM_NOTIFY;
        enqueue(s, pm);
    }
}

// Background shell events: a job that ended on its own wakes the agent.
static void on_bg_event(void* user, u8 ev) {
    AgentSession* s = (AgentSession*)user;
    if (ev == BGE_EXIT) notify_agent(s);
    loop_wake(s, ev != BGE_OUTPUT);
}

// Pull request CI events: finished checks wake the agent.
static void on_pr_event(void* user, u8 ev) {
    AgentSession* s = (AgentSession*)user;
    if (ev == PRE_REPORT) notify_agent(s);
    loop_wake(s, true);
}

static void watch_jobs(AgentSession* s) {
    s->jobs.on_event = on_bg_event;
    s->jobs.user = s;
    s->prs.on_event = on_pr_event;
    s->prs.user = s;
}

static void open_checkpoints(AgentSession* s) {
    char dir[PATH_CAP], err[256];
    s->cp_ok = loop_checkpoints_dir(s->header.id, dir, sizeof(dir)) && cp_open(&s->cp, dir, err, sizeof(err));
}

static void header_from_settings(SessionHeader* h, const SessionSettings* st) {
    h->account = st->account;
    str_copy(h->model, sizeof(h->model), st->model);
    h->effort = st->effort;
    str_copy(h->mode, sizeof(h->mode), perm_mode_name(st->mode));
}

AgentSession* sess_create(const char* project_id, const SessionSettings* st) {
    if (!project_id || !st) return nullptr;
    AgentSession* s = loop_session_alloc();
    if (!s) return nullptr;
    str_copy(s->header.project, sizeof(s->header.project), project_id);
    header_from_settings(&s->header, st);
    if (!session_create(&s->header)) {
        loop_session_free(s);
        return nullptr;
    }
    s->settings = *st;
    open_checkpoints(s);
    watch_jobs(s);
    return s;
}

AgentSession* sess_open(const char* project_id, const char* session_id) {
    if (!project_id || !session_id) return nullptr;
    AgentSession* s = loop_session_alloc();
    if (!s) return nullptr;
    if (!session_load(project_id, session_id, &s->header, &s->tr)) {
        loop_session_free(s);
        return nullptr;
    }
    s->settings.account = s->header.account;
    str_copy(s->settings.model, sizeof(s->settings.model), s->header.model);
    s->settings.effort = s->header.effort;
    if (!perm_mode_parse(s->header.mode, &s->settings.mode)) s->settings.mode = PERM_ASK;
    open_checkpoints(s);
    if (loop_prompt_load(s->header.id, &s->sys_cached, &s->sys_rest, &s->sys_dynamic)) s->prompt_ready = true;
    loop_flag_old_notes(&s->tr);
    const Transcript* t = &s->tr;
    u32 last_assistant = ~0u;
    for (u32 m = 0; m < t->msgs.count; ++m) {
        const Msg* msg = &t->msgs.data[m];
        if (msg->role != ROLE_ASSISTANT) continue;
        usage_accumulate(&s->status.usage_total, &msg->usage);
        s->status.cost_micro_usd += cost_micro_usd(msg->provider, tr_s(t, msg->model), &msg->usage);
        last_assistant = m;
    }
    s->compact_due = last_assistant != ~0u && loop_over_threshold(s, last_assistant);
    loop_rebuild_todos(s);
    watch_jobs(s);
    return s;
}

void sess_close(AgentSession* s) {
    if (!s) return;
    AcquireSRWLockExclusive(&s->lock);
    s->closing = true;          // a background job ending now starts no turn
    ReleaseSRWLockExclusive(&s->lock);
    sess_stop(s);
    if (s->thread) {
        WaitForSingleObject(s->thread, INFINITE);
        CloseHandle(s->thread);
        s->thread = nullptr;
    }
    title_stop(s);
    harness_session_close(s);
    if (s->header_dirty) loop_persist_all(s);
    loop_session_free(s);
}

bool sess_move(const char* from_project, const char* to_project, const char* session_id) {
    return from_project && to_project && session_id && loop_session_move(from_project, to_project, session_id);
}

// ---- reading ----

void sess_lock_read(AgentSession* s) { AcquireSRWLockShared(&s->lock); }
void sess_unlock_read(AgentSession* s) { ReleaseSRWLockShared(&s->lock); }
const SessionHeader* sess_header(const AgentSession* s) { return &s->header; }
const Transcript* sess_transcript(const AgentSession* s) { return &s->tr; }
const StreamAccum* sess_live(const AgentSession* s) { return s->live_active ? s->live : nullptr; }
const TodoList* sess_todos(const AgentSession* s) { return &s->todos; }
const SessStatus* sess_status(const AgentSession* s) { return &s->status; }
const PermissionAsk* sess_permission(const AgentSession* s) { return s->status.state == SS_PERMISSION ? &s->perm : nullptr; }
const QuestionAsk* sess_question(const AgentSession* s) { return s->status.state == SS_QUESTION ? &s->question : nullptr; }
SessionSettings sess_settings(const AgentSession* s) { return s->settings; }
const char* sess_token(const AgentSession* s) { return s->token; }

bool sess_busy(AgentSession* s) {
    AcquireSRWLockShared(&s->lock);
    const bool busy = s->running || s->queue.count;
    ReleaseSRWLockShared(&s->lock);
    return busy;
}

// ---- actions ----

static bool has_secret(const Account* a) {
    char dir[8];
    if (replay_dir_for(a, dir, sizeof(dir))) return true;
    if (a->kind != ACCT_API_KEY && a->kind != ACCT_CHATGPT) return true;   // the turn fails with a clear message
    return account_auth_ready(a);
}

// Queues an item and starts the worker when none runs. Takes ownership of pm. PM_SETTINGS / PM_NOTIFY / PM_RELEASE
// items leave the status alone (no turn, or the worker starts one itself); a closing session takes no PM_NOTIFY.
static bool enqueue(AgentSession* s, PendingMsg* pm) {
    bool ok = true;
    const bool quiet = pm->kind == PM_SETTINGS || pm->kind == PM_NOTIFY || pm->kind == PM_RELEASE;
    if (pm->kind != PM_RELEASE) loop_touch(s);
    AcquireSRWLockExclusive(&s->lock);
    const u8 state_before = s->status.state;
    pm->id = ++s->queue_seq;
    if (s->closing && pm->kind == PM_NOTIFY) {
        ok = false;
    } else if (!vec_push(&s->queue, pm)) {
        ok = false;
    } else if (!s->running) {
        if (s->thread) {        // the previous worker has released the session and is returning
            WaitForSingleObject(s->thread, INFINITE);
            CloseHandle(s->thread);
            s->thread = nullptr;
        }
        s->cancel = false;
        ResetEvent(s->cancel_ev);
        s->running = true;
        s->worker_starting = true;
        if (!quiet) {
            s->status.state = SS_STREAMING;
            s->status.error[0] = 0;
        }
        s->thread = CreateThread(nullptr, 0, loop_worker, s, 0, nullptr);
        if (!s->thread) {
            s->running = false;
            s->worker_starting = false;
            s->status.state = quiet ? state_before : (u8)SS_IDLE;
            --s->queue.count;
            ok = false;
        }
    } else if (!quiet && (s->status.state == SS_IDLE || s->status.state == SS_ERROR)) {
        // The worker is only applying settings (PM_SETTINGS): this message is about to run.
        s->status.state = SS_STREAMING;
        s->status.error[0] = 0;
    }
    s->status.queued = s->running ? loop_queued_msgs(s) : 0;
    ReleaseSRWLockExclusive(&s->lock);
    if (!ok) pending_free(pm);
    loop_wake(s, true);
    return ok;
}

bool sess_send(AgentSession* s, const char* text, const Attachment* att, u32 att_count, const TurnContext* ctx) {
    if (!s || !ctx || ((!text || !text[0]) && !att_count)) return false;
    if (!has_secret(&ctx->account)) return false;
    PendingMsg* pm = pending_make(text, att, att_count, ctx);
    if (!pm) return false;
    title_start(s, text, att, att_count, ctx);
    return enqueue(s, pm);
}

bool sess_retry(AgentSession* s, const TurnContext* ctx) {
    if (!s || !ctx || !has_secret(&ctx->account)) return false;
    AcquireSRWLockShared(&s->lock);
    const bool idle_error = !s->running && s->status.state == SS_ERROR;
    ReleaseSRWLockShared(&s->lock);
    if (!idle_error) return false;
    bool ok = false;
    loop_retry_keep(&s->tr, &ok);       // no worker runs: the transcript is ours to read
    if (!ok) return false;
    PendingMsg* pm = pending_make("", nullptr, 0, ctx);
    if (!pm) return false;
    pm->kind = PM_RETRY;
    return enqueue(s, pm);
}

bool sess_compact(AgentSession* s, const char* focus, const TurnContext* ctx) {
    if (!s || !ctx || !has_secret(&ctx->account)) return false;
    AcquireSRWLockShared(&s->lock);
    const bool running = s->running;
    ReleaseSRWLockShared(&s->lock);
    if (!running && s->tr.msgs.count < 2) return false;
    PendingMsg* pm = pending_make(focus ? focus : "", nullptr, 0, ctx);
    if (!pm) return false;
    pm->kind = PM_COMPACT;
    return enqueue(s, pm);
}

const Transcript* sess_subagent(const AgentSession* s, const char* call_id) {
    if (!s || !call_id) return nullptr;
    for (u32 i = 0; i < s->subruns.count; ++i)
        if (!strcmp(s->subruns.data[i]->call_id, call_id)) return &s->subruns.data[i]->tr;
    return nullptr;
}

u32 sess_subagents(const AgentSession* s, SubagentInfo* out, u32 cap) {
    if (!s || !out) return 0;
    u32 n = 0;
    for (u32 i = 0; i < s->child_count && n < cap; ++i) {      // running native subagents
        AgentSession* c = s->children[i];
        SubagentInfo* o = &out[n++];
        *o = {};
        AcquireSRWLockShared(&c->lock);
        str_copy(o->call_id, sizeof(o->call_id), c->task_call);
        str_copy(o->desc, sizeof(o->desc), c->task_desc);
        o->state = SUB_RUNNING;
        o->sess_state = c->status.state;
        o->start_ms = c->task_start_ms;
        o->msgs = c->tr.msgs.count;
        ReleaseSRWLockShared(&c->lock);
    }
    for (u32 i = 0; i < s->subruns.count && n < cap; ++i) {    // running harness subagents
        const SubRun* r = s->subruns.data[i];
        if (r->state != SUB_RUNNING) continue;
        SubagentInfo* o = &out[n++];
        *o = {};
        str_copy(o->call_id, sizeof(o->call_id), r->call_id);
        str_copy(o->desc, sizeof(o->desc), r->desc);
        o->state = SUB_RUNNING;
        o->sess_state = r->sess_state;
        o->start_ms = r->start_ms;
        o->msgs = r->tr.msgs.count;
    }
    for (u32 k = 0; k < n; ++k)
        for (u32 j = k + 1; j < n; ++j)
            if (out[j].start_ms < out[k].start_ms) {
                const SubagentInfo t = out[k];
                out[k] = out[j];
                out[j] = t;
            }
    for (u32 i = s->subruns.count; i-- > 0 && n < cap;) {       // finished, newest first
        const SubRun* r = s->subruns.data[i];
        if (r->state == SUB_RUNNING) continue;
        SubagentInfo* o = &out[n++];
        *o = {};
        str_copy(o->call_id, sizeof(o->call_id), r->call_id);
        str_copy(o->desc, sizeof(o->desc), r->desc);
        o->state = r->state;
        o->sess_state = SS_IDLE;
        o->start_ms = r->start_ms;
        o->end_ms = r->end_ms;
        o->msgs = r->tr.msgs.count;
    }
    return n;
}

bool sess_subagent_lock(AgentSession* s, const char* call_id, SubagentView* out) {
    *out = {};
    if (!s || !call_id || !call_id[0]) return false;
    for (u32 i = 0; i < s->child_count; ++i) {
        AgentSession* c = s->children[i];
        if (strcmp(c->task_call, call_id)) continue;
        AcquireSRWLockShared(&c->lock);
        out->locked = c;
        out->tr = &c->tr;
        out->live = c->live_active ? c->live : nullptr;
        out->running = true;
        out->sess_state = c->status.state;
        return true;
    }
    for (u32 i = 0; i < s->subruns.count; ++i) {
        const SubRun* r = s->subruns.data[i];
        if (strcmp(r->call_id, call_id)) continue;
        out->tr = &r->tr;
        out->running = r->state == SUB_RUNNING;
        out->sess_state = out->running ? r->sess_state : (u8)SS_IDLE;
        out->live = out->running && r->live && r->live->count ? r->live : nullptr;
        return true;
    }
    return false;
}

void sess_subagent_unlock(SubagentView* v) {
    if (v && v->locked) ReleaseSRWLockShared(&v->locked->lock);
    if (v) *v = {};
}

// Flags the running turn and its subagents as cancelled. Caller holds the lock; cancel_request follows outside it.
static bool cancel_turn(AgentSession* s) {
    if (!s->running) return false;
    s->cancel = true;
    SetEvent(s->cancel_ev);
    loop_xask_withdraw(s);
    for (u32 i = 0; i < s->child_count; ++i) {     // running subagents stop with their parent
        AgentSession* c = s->children[i];
        c->cancel = true;
        SetEvent(c->cancel_ev);
        EnterCriticalSection(&c->call_cs);
        if (c->call) http_cancel(c->call);
        LeaveCriticalSection(&c->call_cs);
    }
    return true;
}

static void cancel_request(AgentSession* s) {
    EnterCriticalSection(&s->call_cs);
    if (s->call) http_cancel(s->call);
    LeaveCriticalSection(&s->call_cs);
    loop_wake(s, true);
}

void sess_stop(AgentSession* s) {
    if (!s) return;
    AcquireSRWLockExclusive(&s->lock);
    const bool running = cancel_turn(s);
    for (u32 i = 0; i < s->queue.count; ++i) pending_free(s->queue.data[i]);
    s->queue.count = 0;
    s->status.queued = 0;
    s->worker_starting = false;
    ReleaseSRWLockExclusive(&s->lock);
    if (running) cancel_request(s);
}

// Items the UI may see as waiting: user messages and compactions the worker hasn't taken yet.
static bool visible_waiting(const AgentSession* s, u32 i) {
    if (i == 0 && s->worker_starting) return false;
    const u8 k = s->queue.data[i]->kind;
    return k == PM_SEND || k == PM_COMPACT;
}

u32 loop_queued_msgs(const AgentSession* s) {
    u32 n = 0;
    for (u32 i = 0; i < s->queue.count; ++i) n += visible_waiting(s, i);
    return n;
}

bool sess_queued(const AgentSession* s, u32 i, QueuedMsg* out) {
    if (!s) return false;
    for (u32 q = 0; q < s->queue.count; ++q) {
        if (!visible_waiting(s, q)) continue;
        if (i--) continue;
        const PendingMsg* pm = s->queue.data[q];
        out->id = pm->id;
        out->compact = pm->kind == PM_COMPACT;
        out->text = pm->text ? pm->text : "";
        out->att_count = pm->att_count;
        return true;
    }
    return false;
}

// Index of a waiting item in the queue; ~0u when it isn't there (or has started).
static u32 find_waiting(const AgentSession* s, u32 id) {
    for (u32 q = 0; q < s->queue.count; ++q)
        if (s->queue.data[q]->id == id) return visible_waiting(s, q) ? q : ~0u;
    return ~0u;
}

bool sess_unqueue(AgentSession* s, u32 id) {
    if (!s) return false;
    AcquireSRWLockExclusive(&s->lock);
    const u32 q = find_waiting(s, id);
    PendingMsg* pm = nullptr;
    if (q != ~0u) {
        pm = s->queue.data[q];
        memmove(s->queue.data + q, s->queue.data + q + 1, (s->queue.count - q - 1) * sizeof(PendingMsg*));
        --s->queue.count;
        s->status.queued = loop_queued_msgs(s);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (!pm) return false;
    pending_free(pm);
    loop_wake(s, true);
    return true;
}

bool sess_send_now(AgentSession* s, u32 id) {
    if (!s) return false;
    AcquireSRWLockExclusive(&s->lock);
    const u32 q = find_waiting(s, id);
    bool running = false;
    if (q != ~0u) {
        // Ahead of everything still waiting, after settings changes (they apply first) and a starting worker's item.
        u32 to = s->worker_starting ? 1 : 0;
        while (to < q && s->queue.data[to]->kind == PM_SETTINGS) ++to;
        PendingMsg* pm = s->queue.data[q];
        memmove(s->queue.data + to + 1, s->queue.data + to, (q - to) * sizeof(PendingMsg*));
        s->queue.data[to] = pm;
        running = cancel_turn(s);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (running) cancel_request(s);
    return q != ~0u;
}

void sess_answer_permission(AgentSession* s, u8 answer, const char* deny_message) {
    AcquireSRWLockExclusive(&s->lock);
    if (s->status.state == SS_PERMISSION && !s->answered) {
        s->perm_answer = answer <= PANS_DENY ? answer : (u8)PANS_DENY;
        str_copy(s->deny_msg, sizeof(s->deny_msg), deny_message ? deny_message : "");
        s->answered = true;
        SetEvent(s->answer_ev);
    }
    ReleaseSRWLockExclusive(&s->lock);
}

void sess_answer_question(AgentSession* s, const char* answer) {
    const char* a = answer ? answer : "";
    const u32 len = (u32)strnlen(a, ANSWER_MAX);
    AcquireSRWLockExclusive(&s->lock);
    const bool ext = loop_xask_answer(s, a, len);       // a harness agent's ask_user collects it on its next poll
    if (!ext && s->status.state == SS_QUESTION && !s->answered) {
        s->answer_text.count = 0;
        buf_append(&s->answer_text, a, len);
        s->answered = true;
        SetEvent(s->answer_ev);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (ext) loop_wake(s, true);
}

void sess_touch(AgentSession* s) {
    if (s) loop_touch(s);
}

bool sess_release_agent(AgentSession* s, u32 idle_ms) {
    if (!s) return false;
    const u64 now = GetTickCount64();
    if (now < s->release_retry_ms) return false;
    // s->harness is only touched by a worker, and none runs while !running.
    AcquireSRWLockShared(&s->lock);
    const bool idle = s->harness && !s->running && !s->queue.count && !s->closing && now - s->active_ms.load() >= idle_ms;
    ReleaseSRWLockShared(&s->lock);
    if (!idle) return false;
    s->release_retry_ms = now + RELEASE_RETRY_MS;
    PendingMsg* pm = (PendingMsg*)calloc(1, sizeof(PendingMsg));
    if (!pm) return false;
    pm->kind = PM_RELEASE;
    return enqueue(s, pm);
}

void sess_set_settings(AgentSession* s, const SessionSettings* st) {
    AcquireSRWLockExclusive(&s->lock);
    const SessionSettings old = s->settings;
    s->settings = *st;
    header_from_settings(&s->header, st);
    s->header_dirty = true;
    // A harness agent that is up and idle gets a model / effort / mode change right away (a running turn's
    // worker applies the mode mid-turn, the rest at the next turn's start). s->harness is only touched by a
    // worker, and none runs here.
    const bool apply = s->harness && !s->running && old.account == st->account &&
                       (old.effort != st->effort || old.mode != st->mode || strcmp(old.model, st->model));
    if (s->running && old.mode != st->mode) s->mode_changed = true;
    // Full access asks nothing: a prompt on screen is allowed (own loop: the next calls see the mode too).
    if (st->mode == PERM_FULL && old.mode != PERM_FULL && s->status.state == SS_PERMISSION && !s->answered) {
        s->perm_answer = PANS_ALLOW;
        s->deny_msg[0] = 0;
        s->answered = true;
        SetEvent(s->answer_ev);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (apply) {
        if (PendingMsg* pm = (PendingMsg*)calloc(1, sizeof(PendingMsg))) {
            pm->kind = PM_SETTINGS;
            enqueue(s, pm);
        }
    }
    loop_wake(s, true);
}

void sess_set_title(AgentSession* s, const char* title) {
    AcquireSRWLockExclusive(&s->lock);
    str_copy(s->header.title, sizeof(s->header.title), title ? title : "");
    s->title_auto = false;
    ReleaseSRWLockExclusive(&s->lock);
    EnterCriticalSection(&s->io_cs);
    session_set_title(s->header.project, s->header.id, s->header.title);
    LeaveCriticalSection(&s->io_cs);
    loop_wake(s, true);
}

void sess_set_flags(AgentSession* s, u8 flags) {
    AcquireSRWLockExclusive(&s->lock);
    s->header.flags = flags;
    ReleaseSRWLockExclusive(&s->lock);
    EnterCriticalSection(&s->io_cs);
    session_set_flags(s->header.project, s->header.id, flags);
    LeaveCriticalSection(&s->io_cs);
    loop_wake(s, true);
}

bool sess_rewind(AgentSession* s, u32 keep, Vec<char>* report) {
    AcquireSRWLockShared(&s->lock);
    const bool running = s->running;
    ReleaseSRWLockShared(&s->lock);
    if (running) return false;
    if (keep > s->tr.msgs.count) keep = s->tr.msgs.count;
    if (s->cp_ok) {
        // Writes made while answering message i are logged under turn (user messages in [0, i]) + 1.
        AcquireSRWLockExclusive(&s->cp_lock);
        const bool ok = cp_rewind(&s->cp, loop_turn_of(&s->tr, keep) + 1, report);
        ReleaseSRWLockExclusive(&s->cp_lock);
        if (!ok) return false;
    }
    if (keep == 0) title_stop(s);
    // Drop the harness agent and its saved ACP session id so rewound / unsent messages are never remembered.
    harness_session_close(s);
    hstore_clear(s->header.id);
    AcquireSRWLockExclusive(&s->lock);
    tr_truncate(&s->tr, keep);
    s->seen_rest.count = 0;
    // Drop finished subagent runs whose launching tool call was truncated away.
    if (s->subruns.count) {
        u32 w = 0;
        for (u32 i = 0; i < s->subruns.count; ++i) {
            SubRun* r = s->subruns.data[i];
            bool kept = false;
            for (u32 mi = 0; mi < s->tr.msgs.count && !kept; ++mi) {
                const Msg* m = &s->tr.msgs.data[mi];
                for (u32 pi = 0; pi < m->part_count; ++pi) {
                    const Part* p = tr_part(&s->tr, mi, pi);
                    if (p->kind == PART_TOOL_CALL && !strcmp(tr_s(&s->tr, p->id), r->call_id)) {
                        kept = true;
                        break;
                    }
                }
            }
            if (kept || r->state == SUB_RUNNING) s->subruns.data[w++] = r;
            else {
                if (r->free_ctx && r->ctx) r->free_ctx(r->ctx);
                if (r->live) {
                    accum_free(r->live);
                    free(r->live);
                }
                tr_free(&r->tr);
                free(r);
            }
        }
        s->subruns.count = w;
    }
    u32 last_assistant = ~0u;
    for (u32 m = s->tr.msgs.count; m-- > 0;)
        if (s->tr.msgs.data[m].role == ROLE_ASSISTANT) { last_assistant = m; break; }
    s->compact_due = last_assistant != ~0u && loop_over_threshold(s, last_assistant);
    if (!s->tr.msgs.count && s->title_auto) {
        s->header.title[0] = 0;
        s->title_tried = false;
        s->title_auto = false;
        s->header_dirty = true;
    }
    s->status.state = SS_IDLE;
    s->status.error[0] = 0;
    ++s->status.tr_gen;
    ReleaseSRWLockExclusive(&s->lock);
    loop_persist_all(s);
    loop_rebuild_todos(s);
    loop_wake(s, true);
    return true;
}

u32 sess_rewind_preview(AgentSession* s, u32 keep, Vec<char>* files) {
    if (!s || !s->cp_ok) return 0;
    if (keep > s->tr.msgs.count) keep = s->tr.msgs.count;
    const u32 turn = loop_turn_of(&s->tr, keep) + 1;
    AcquireSRWLockShared(&s->cp_lock);
    const u32 n = cp_changed_files(&s->cp, turn, files);    // the entries cp_rewind(turn) restores, same order
    ReleaseSRWLockShared(&s->cp_lock);
    return n;
}

u32 sess_bg_list(AgentSession* s, BgJobInfo* out, u32 cap, u32* gen) {
    if (!s) return 0;
    u32 g0 = 0;
    BgJobInfo all[BGJOB_MAX + EXT_BGJOB_MAX];
    u32 total = bgjobs_list(&s->jobs, all, BGJOB_MAX, &g0);
    AcquireSRWLockShared(&s->ext_jobs.lock);
    const u32 g1 = s->ext_jobs.gen;
    for (u32 i = 0; i < EXT_BGJOB_MAX && total < ARRAY_COUNT(all); ++i) {
        const ExtBgJob* e = &s->ext_jobs.jobs[i];
        if (!e->id) continue;
        BgJobInfo* o = &all[total++];
        *o = {};
        o->id = e->id;
        o->state = e->state;
        o->external = true;
        o->exit_code = e->exit_code;
        o->start_ms = e->start_ms;
        o->end_ms = e->end_ms;
        o->out_bytes = e->fallback_out.count;
        str_copy(o->description, sizeof(o->description), e->description);
        str_copy(o->command, sizeof(o->command), e->command);
    }
    ReleaseSRWLockShared(&s->ext_jobs.lock);
    if (gen) *gen = g0 + g1;
    // Sort: running first (oldest first), then ended (newest first).
    for (u32 i = 0; i < total; ++i) {
        for (u32 j = i + 1; j < total; ++j) {
            const bool ri = all[i].state == BGJ_RUNNING, rj = all[j].state == BGJ_RUNNING;
            const bool swap = (!ri && rj) || (ri && rj && all[j].start_ms < all[i].start_ms) ||
                              (!ri && !rj && all[j].end_ms > all[i].end_ms);
            if (swap) {
                const BgJobInfo tmp = all[i];
                all[i] = all[j];
                all[j] = tmp;
            }
        }
    }
    const u32 n = total < cap ? total : cap;
    for (u32 i = 0; i < n; ++i) out[i] = all[i];
    return n;
}

bool sess_bg_detail(AgentSession* s, u32 id, BgJobInfo* info, Vec<char>* command, Vec<char>* cwd, Vec<char>* output) {
    if (!s || !id) return false;
    if (id <= EXT_BGJOB_ID_BASE) return bgjobs_detail(&s->jobs, id, info, command, cwd, output);
    char log_path[PATH_CAP] = "";
    Vec<char> fallback = {};
    bool found = false;
    AcquireSRWLockShared(&s->ext_jobs.lock);
    for (u32 i = 0; i < EXT_BGJOB_MAX; ++i) {
        const ExtBgJob* e = &s->ext_jobs.jobs[i];
        if (e->id != id) continue;
        found = true;
        if (info) {
            *info = {};
            info->id = e->id;
            info->state = e->state;
            info->external = true;
            info->exit_code = e->exit_code;
            info->start_ms = e->start_ms;
            info->end_ms = e->end_ms;
            info->out_bytes = e->fallback_out.count;
            str_copy(info->description, sizeof(info->description), e->description);
            str_copy(info->command, sizeof(info->command), e->command);
        }
        if (command) {
            command->count = 0;
            buf_printf(command, "%s", e->command);
            buf_append(command, "", 1);
        }
        if (cwd) {
            cwd->count = 0;
            buf_printf(cwd, "%s", e->cwd);
            buf_append(cwd, "", 1);
        }
        str_copy(log_path, sizeof(log_path), e->log_path);
        if (e->fallback_out.count) buf_append(&fallback, e->fallback_out.data, e->fallback_out.count);
        break;
    }
    ReleaseSRWLockShared(&s->ext_jobs.lock);
    if (!found) {
        vec_free(&fallback);
        return false;
    }
    if (output) {
        output->count = 0;
        Vec<char> raw = {};
        char err[128];
        if (log_path[0] && fs_read(log_path, &raw, BGJOB_LOG_CAP * 2, err, sizeof(err)) && raw.count) {
            const u32 off = raw.count > BGJOB_LOG_CAP ? raw.count - BGJOB_LOG_CAP : 0;
            shell_clean_output(raw.data + off, raw.count - off, output);
            if (info) info->out_bytes = raw.count;
        } else if (fallback.count) {
            shell_clean_output(fallback.data, fallback.count, output);
        }
        buf_append(output, "", 1);
        vec_free(&raw);
    }
    vec_free(&fallback);
    return true;
}

bool sess_bg_stop(AgentSession* s, u32 id) {
    if (!s || !id || id > EXT_BGJOB_ID_BASE) return false;
    return bgjobs_stop(&s->jobs, id);
}

u32 sess_bg_running(AgentSession* s) {
    BgJobInfo rows[BGJOB_MAX + EXT_BGJOB_MAX];
    const u32 n = sess_bg_list(s, rows, ARRAY_COUNT(rows), nullptr);
    u32 running = 0;
    for (u32 i = 0; i < n; ++i) running += rows[i].state == BGJ_RUNNING;
    return running;
}

u32 sess_bg_stop_all(AgentSession* s) {
    if (!s) return 0;
    BgJobInfo rows[BGJOB_MAX];
    const u32 n = bgjobs_list(&s->jobs, rows, BGJOB_MAX, nullptr);
    u32 stopped = 0;
    for (u32 i = 0; i < n; ++i)
        if (rows[i].state == BGJ_RUNNING) stopped += bgjobs_stop(&s->jobs, rows[i].id);
    return stopped;
}

u32 sess_pr_list(AgentSession* s, PrWatch* out, u32 cap, u32* gen) { return s ? prwatch_list(&s->prs, out, cap, gen) : 0; }

bool sess_pr_watch(AgentSession* s, const PrRef* ref, const TurnContext* ctx) {
    if (!s || !ref || !ctx) return false;
    TurnCopy copy;
    if (!turn_copy(&copy, ctx)) {
        turn_free(&copy);
        return false;
    }
    AcquireSRWLockExclusive(&s->lock);
    if (s->have_notify_ctx) turn_free(&s->notify_ctx);
    s->notify_ctx = copy;
    s->have_notify_ctx = true;
    ReleaseSRWLockExclusive(&s->lock);
    return prwatch_add(&s->prs, ref, ctx->root, true);
}

bool sess_pr_review(AgentSession* s, const PrRef* ref, const char* focus, const TurnContext* ctx) {
    if (!s || !ref || !ref->number || !ctx || !has_secret(&ctx->account)) return false;
    Vec<char> prompt = {};
    prwatch_review_prompt(ref, focus, &prompt);
    vec_push(&prompt, '\0');
    PendingMsg* pm = prompt.data ? pending_make(prompt.data, nullptr, 0, ctx) : nullptr;
    if (pm) {
        pm->watch_after = *ref;
        title_start(s, prompt.data, nullptr, 0, ctx);
    }
    vec_free(&prompt);
    return pm && enqueue(s, pm);
}

bool sess_pr_set_fix(AgentSession* s, u32 id, u8 fix) {
    if (!s || !prwatch_set_fix(&s->prs, id, fix)) return false;
    loop_wake(s, true);
    return true;
}

bool sess_pr_remove(AgentSession* s, u32 id) {
    if (!s || !prwatch_remove(&s->prs, id)) return false;
    loop_wake(s, true);
    return true;
}

u32 sess_changed_files(AgentSession* s, Vec<char>* out) {
    if (!s->cp_ok) return 0;
    AcquireSRWLockShared(&s->cp_lock);
    const u32 n = cp_changed_files(&s->cp, 0, out);
    ReleaseSRWLockShared(&s->cp_lock);
    return n;
}

bool sess_original(AgentSession* s, const char* path, Vec<char>* out, bool* existed) {
    if (!s->cp_ok) return false;
    AcquireSRWLockShared(&s->cp_lock);
    const bool ok = cp_original(&s->cp, path, 0, out, existed);
    ReleaseSRWLockShared(&s->cp_lock);
    return ok;
}
