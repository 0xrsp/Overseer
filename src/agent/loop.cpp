// The worker: one thread per running session. Takes queued items one by one: a user message runs a turn
// (request → stream → commit → tools → request ... until the model stops, the user stops it or an error ends it),
// a retry re-runs a failed turn's requests, a compaction summarizes the conversation.
#include "acct/accounts.h"
#include "acct/usage.h"
#include "agent/cost.h"
#include "agent/loop_internal.h"
#include "agent/account_auth.h"
#include "agent/harness.h"
#include "agent/replay.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "llm/models.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 TURN_REQUEST_MAX = 200;
constexpr u32 SUB_REQUEST_MAX = 100;    // one subagent run
constexpr u32 RETRY_MAX = 5;
constexpr u32 SPECS_MAX = 64;

f64 jitter(AgentSession* s) {      // 0 .. 0.5 s
    u64 x = s->rng ? s->rng : 0x9E3779B97F4A7C15ull;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    s->rng = x;
    return (f64)(x % 500) / 1000.0;
}

u32 assistant_count(const Transcript* t) {
    u32 n = 0;
    for (u32 i = 0; i < t->msgs.count; ++i) n += t->msgs.data[i].role == ROLE_ASSISTANT;
    return n;
}

bool has_calls(const Transcript* t, u32 m) {
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        if (p->kind == PART_TOOL_CALL && !(p->flags & PF_SERVER_TOOL)) return true;
    }
    return false;
}

// Commits what s->live holds (always for a complete response; partial ones only when something streamed) and
// books its usage (a subagent's also on its parent). Returns the message index or ~0u.
u32 commit_live(AgentSession* s, const char* model, bool complete, u8 force_stop) {
    const Account* acc = &s->cur.account;
    AcquireSRWLockExclusive(&s->lock);
    StreamAccum* a = s->live;
    if (force_stop && (a->stop == STOP_NONE || a->stop == STOP_ERROR)) a->stop = force_stop;
    if (!a->model[0]) str_copy(a->model, sizeof(a->model), model);
    const u32 m = complete || a->count ? accum_commit(a, &s->tr, acc->provider, acc->id) : ~0u;
    if (m != ~0u) s->tr.msgs.data[m].effort = s->req_effort;
    const Usage u = a->usage;
    const u64 cost = cost_micro_usd(acc->provider, a->model, &u);
    usage_accumulate(&s->status.usage_total, &u);
    s->status.cost_micro_usd += cost;
    accum_free(a);
    s->live_active = false;
    ReleaseSRWLockExclusive(&s->lock);
    if (s->parent) {
        AcquireSRWLockExclusive(&s->parent->lock);
        usage_accumulate(&s->parent->status.usage_total, &u);
        s->parent->status.cost_micro_usd += cost;
        ReleaseSRWLockExclusive(&s->parent->lock);
        loop_wake(s->parent, false);
    }
    if (m != ~0u) loop_persist(s, m);
    if (u.input || u.output || u.cache_read || u.cache_write) usage_add(acc->id, &u, cost);
    loop_wake(s, true);
    return m;
}

void add_switch_notice(AgentSession* s, const char* model) {
    const Transcript* t = &s->tr;
    u8 last = PROV_NONE;
    for (u32 i = t->msgs.count; i-- > 0;)
        if (t->msgs.data[i].role == ROLE_ASSISTANT) { last = t->msgs.data[i].provider; break; }
    const u8 now = s->cur.account.provider;
    if (last == PROV_NONE || last == now) return;
    const ProviderAdapter* ad = provider_adapter(now);
    const ModelCaps* caps = model_find(now, model);
    char text[256];
    snprintf(text, sizeof(text), "Switched to %s (%s)", caps ? caps->name : model[0] ? model : "?", ad ? ad->name : provider_id(now));
    AcquireSRWLockExclusive(&s->lock);
    const u32 m = tr_add_msg(&s->tr, ROLE_USER, PROV_NONE, s->cur.account.id);
    if (m != ~0u) tr_add_notice(&s->tr, m, text);
    ReleaseSRWLockExclusive(&s->lock);
    if (m != ~0u) loop_persist(s, m);
}

// Request with retries. The accum holds the response (or what streamed before the failure).
void request_with_retry(AgentSession* s, const ReqSpec* rq, ReqResult* rr) {
    StreamAccum* target = rq->accum ? rq->accum : s->live;
    for (u32 attempt = 0;; ++attempt) {
        loop_set_state(s, SS_STREAMING);
        loop_request(s, rq, rr);
        if (rr->outcome != RO_RETRY || s->cancel) break;
        if (attempt >= RETRY_MAX) {
            rr->outcome = RO_ERROR;
            break;
        }
        const f64 delay = rr->retry_after > 0 ? rr->retry_after : (f64)(1u << attempt) + jitter(s);
        AcquireSRWLockExclusive(&s->lock);
        s->status.state = SS_RETRY_WAIT;
        s->status.retry_at = timer_now() + delay;
        snprintf(s->status.error, sizeof(s->status.error), "%s", rr->error);
        accum_free(target);         // the partial response of a failed attempt is dropped
        if (target == s->live) s->live_active = false;
        ReleaseSRWLockExclusive(&s->lock);
        loop_wake(s, true);
        if (loop_wait_cancel(s, (u32)(delay * 1000.0))) break;
    }
    if (s->cancel) rr->outcome = RO_CANCELLED;
}

// Harness accounts run turns in the vendor's agent (it compacts / retries on its own); replay runs stay native.
bool uses_harness(AgentSession* s) {
    char replay[8];
    return s->cur.account.kind == ACCT_HARNESS && !replay_dir_for(&s->cur.account, replay, sizeof(replay));
}

// Message for a stopped / failed request: closes the turn's open calls.
void end_failed(AgentSession* s, const char* model, const ReqResult* rr) {
    if (rr->outcome == RO_CANCELLED) {
        commit_live(s, model, false, STOP_CANCELLED);
        loop_close_calls(s, "Cancelled by the user");
        return;
    }
    commit_live(s, model, false, STOP_ERROR);
    loop_close_calls(s, "Interrupted: the request failed");
    loop_fail(s, rr->error);
}

// The "instructions changed" note as a PF_APP_NOTE part of message m (under the exclusive lock).
void add_note_part(AgentSession* s, u32 m, const Vec<char>* note) {
    if (note->count && note->data[0] && tr_add_text(&s->tr, m, note->data, (u32)strlen(note->data)))
        s->tr.parts.data[s->tr.parts.count - 1].flags |= PF_APP_NOTE;
}

// What the agent of this turn knows of the instructions (loop_prompt_prepare).
u8 instr_base(AgentSession* s) {
    if (!uses_harness(s)) return IB_TRANSCRIPT;
    return harness_running(s) ? IB_RUNNING_AGENT : IB_NEW_AGENT;
}

// A user message carrying only the "instructions changed" note (retry / compaction add no message of their own).
// Native sessions only.
void add_note_msg(AgentSession* s) {
    Vec<char> note = {};
    loop_prompt_prepare(s, &s->cur, IB_TRANSCRIPT, &note);
    if (note.count && note.data[0]) {
        AcquireSRWLockExclusive(&s->lock);
        const u32 m = tr_add_msg(&s->tr, ROLE_USER, PROV_NONE, s->cur.account.id);
        if (m != ~0u) add_note_part(s, m, &note);
        ReleaseSRWLockExclusive(&s->lock);
        if (m != ~0u) loop_persist(s, m);
    }
    vec_free(&note);
}

void run_compact(AgentSession* s, const char* focus) {
    loop_repair(s);
    if (s->tr.msgs.count < 2) return;
    char err[600];
    if (!loop_compact(s, focus, false, err, sizeof(err)) && !s->cancel) {
        char msg[700];
        snprintf(msg, sizeof(msg), "Compaction failed: %s", err);
        loop_fail(s, msg);
    }
}

void run_retry(AgentSession* s) {
    bool ok = false;
    const u32 keep = loop_retry_keep(&s->tr, &ok);
    if (keep < s->tr.msgs.count) {
        AcquireSRWLockExclusive(&s->lock);
        tr_truncate(&s->tr, keep);
        ++s->status.tr_gen;
        ReleaseSRWLockExclusive(&s->lock);
        loop_persist_all(s);
    }
    loop_repair(s);
    if (!ok) {
        loop_fail(s, "Nothing to retry: the last turn ended normally.");
        return;
    }
    char model[96];
    u8 effort;
    loop_pick_model(s, model, sizeof(model), &effort);
    add_switch_notice(s, model);
    add_note_msg(s);
    loop_wake(s, true);
    loop_run_requests(s);
}

void run_turn(AgentSession* s, PendingMsg* pm) {
    if (s->have_cur) turn_free(&s->cur);
    s->cur = pm->ctx;
    s->have_cur = true;
    pm->ctx = {};
    loop_scan_ro_roots(s);

    if (pm->kind != PM_SEND && uses_harness(s)) {
        loop_fail(s, pm->kind == PM_COMPACT ? "Compaction is handled by the harness agent itself." : "Retry isn't available for harness sessions: send the message again.");
        return;
    }
    if (uses_harness(s)) s->compact_due = false;
    // The instructions note is decided after compaction / retry changed the transcript (it may have dropped one).
    if (pm->kind == PM_COMPACT) {
        run_compact(s, pm->text);
        add_note_msg(s);
        return;
    }
    if (pm->kind == PM_RETRY) {
        run_retry(s);
        return;
    }
    loop_repair(s);
    if (s->compact_due) {       // the last response passed the threshold: start this turn from a summary
        s->compact_due = false;
        char err[600];
        loop_compact(s, nullptr, false, err, sizeof(err));     // on failure the turn goes on uncompacted
        if (s->cancel) return;
    }
    Vec<char> note = {};
    loop_prompt_prepare(s, &s->cur, instr_base(s), &note);
    char model[96];
    u8 effort;
    loop_pick_model(s, model, sizeof(model), &effort);
    add_switch_notice(s, model);

    Vec<char> report = {};      // background shells that ended since the agent last heard (native turns only)
    Vec<char> ci = {};          // CI results of pull requests the agent opened
    if (!s->parent && !uses_harness(s)) bgjobs_take_report(&s->jobs, &report);
    if (!s->parent) prwatch_take_report(&s->prs, &ci);
    AcquireSRWLockExclusive(&s->lock);
    const u32 m = turn_add_user_msg(&s->tr, pm, note.data, note.data ? (u32)strlen(note.data) : 0);
    if (m != ~0u) {
        loop_add_bg_report(s, m, &report);
        loop_add_bg_report(s, m, &ci);
    }
    ReleaseSRWLockExclusive(&s->lock);
    vec_free(&report);
    vec_free(&ci);
    vec_free(&note);
    if (m == ~0u) { loop_fail(s, "Out of memory"); return; }
    loop_persist(s, m);
    loop_wake(s, true);
    // Harness accounts (Claude Code / Codex / Antigravity over ACP) run the turn in the vendor's agent instead of
    // the native request loop (agent/harness.h).
    if (uses_harness(s)) {
        harness_run_turn(s);
        // The agent's ask_user question ends with its turn: off the screen before queued settings / releases run.
        AcquireSRWLockExclusive(&s->lock);
        loop_xask_withdraw(s);
        ReleaseSRWLockExclusive(&s->lock);
        loop_wake(s, true);
    } else {
        loop_run_requests(s);
    }
}

// PM_NOTIFY: background shells ended on their own, or a pull request's CI finished, while nobody was talking to
// the agent. Runs a turn whose user message is only the reports (and an instructions note); nothing when the agent
// already knows (it read the output meanwhile, or the report went out after some tool results or with a user
// message). Harness sessions only hear about CI (their background shells are the agent's own).
void run_notify(AgentSession* s) {
    if (s->parent) return;
    if (!s->have_cur) {         // no turn since the session was opened: the context /watch left (sess_pr_watch)
        AcquireSRWLockExclusive(&s->lock);
        if (s->have_notify_ctx) {
            s->cur = s->notify_ctx;
            s->notify_ctx = {};
            s->have_notify_ctx = false;
            s->have_cur = true;
        }
        ReleaseSRWLockExclusive(&s->lock);
        if (!s->have_cur) return;
        loop_scan_ro_roots(s);
    }
    const bool harness = uses_harness(s);
    Vec<char> report = {}, ci = {};
    if (!harness) bgjobs_take_report(&s->jobs, &report);
    prwatch_take_report(&s->prs, &ci);
    if (!report.count && !ci.count) return;
    AcquireSRWLockExclusive(&s->lock);
    s->cancel = false;
    ResetEvent(s->cancel_ev);
    ++s->status.turn;
    s->status.state = SS_STREAMING;
    s->status.error[0] = 0;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
    loop_repair(s);
    if (harness) s->compact_due = false;
    if (s->compact_due) {       // as for a user message: start from a summary when the context is nearly full
        s->compact_due = false;
        char err[600];
        loop_compact(s, nullptr, false, err, sizeof(err));
        if (s->cancel) {
            vec_free(&report);
            vec_free(&ci);
            return;
        }
    }
    Vec<char> note = {};
    loop_prompt_prepare(s, &s->cur, IB_TRANSCRIPT, &note);
    char model[96];
    u8 effort;
    loop_pick_model(s, model, sizeof(model), &effort);
    add_switch_notice(s, model);
    AcquireSRWLockExclusive(&s->lock);
    const u32 m = tr_add_msg(&s->tr, ROLE_USER, PROV_NONE, s->cur.account.id);
    if (m != ~0u) {
        add_note_part(s, m, &note);
        loop_add_bg_report(s, m, &report);
        loop_add_bg_report(s, m, &ci);
    }
    ReleaseSRWLockExclusive(&s->lock);
    vec_free(&note);
    vec_free(&report);
    vec_free(&ci);
    if (m == ~0u) { loop_fail(s, "Out of memory"); return; }
    loop_persist(s, m);
    loop_wake(s, true);
    if (harness) harness_run_turn(s);
    else loop_run_requests(s);
}

}  // namespace

bool loop_add_bg_report(AgentSession* s, u32 m, const Vec<char>* report) {
    if (!report->count || !tr_add_text(&s->tr, m, report->data, report->count)) return false;
    s->tr.parts.data[s->tr.parts.count - 1].flags |= PF_APP_NOTE;
    return true;
}

void loop_watch_prs(AgentSession* s, u32 from, const PrRef* watch_after) {
    if (s->parent || !s->have_cur) return;
    if (from > s->tr.msgs.count) from = 0;      // compacted meanwhile: the summary holds no tool calls
    PrRef refs[PRWATCH_MAX];
    bool pushed = false;
    const u32 n = prwatch_scan(&s->tr, from, refs, PRWATCH_MAX, &pushed);
    if (s->cur.watch_ci)
        for (u32 i = 0; i < n; ++i) prwatch_add(&s->prs, &refs[i], nullptr, false);
    if (watch_after && watch_after->number && !s->cancel) {
        AcquireSRWLockShared(&s->lock);
        const bool err = s->status.state == SS_ERROR;
        ReleaseSRWLockShared(&s->lock);
        if (!err) prwatch_add(&s->prs, watch_after, s->cur.root, true);
    }
    if (pushed) prwatch_resume(&s->prs);
}

void loop_pick_model(AgentSession* s, char* out, u32 cap, u8* effort) {
    AcquireSRWLockShared(&s->lock);
    const SessionSettings st = s->settings;
    ReleaseSRWLockShared(&s->lock);
    const Account* acc = &s->cur.account;
    if (st.model[0]) str_copy(out, cap, st.model);
    else if (acc->model[0]) str_copy(out, cap, acc->model);
    else {
        const ModelCaps* first = nullptr;
        str_copy(out, cap, model_list(acc->provider, &first, 1) ? first->id : "");
    }
    *effort = st.effort != EFF_DEFAULT ? st.effort : acc->effort;
}

void loop_exchange(AgentSession* s, const Transcript* t, RequestOpts* o, StreamAccum* accum, const char* replay_sub, u32 replay_n,
                   ReqResult* rr) {
    *rr = {};
    const Account* acc = &s->cur.account;
    char replay[1024];
    const bool rp = replay_dir_for(acc, replay, sizeof(replay));
    if (rp && replay_sub && replay_sub[0]) {
        str_append(replay, sizeof(replay), "\\");
        str_append(replay, sizeof(replay), replay_sub);
    }
    // Auth per request: tokens (Sign in with ChatGPT) may need a refresh during a long turn.
    AccountAuth auth = {};
    if (rp) {
        auth.ad = provider_adapter(acc->provider);
        if (!auth.ad) auth.ad = provider_adapter(PROV_ANTHROPIC);    // the recording's format decides later
        if (!auth.ad) {
            rr->outcome = RO_ERROR;
            snprintf(rr->error, sizeof(rr->error), "No adapter for this account's provider");
            return;
        }
    } else if (!account_auth(acc, &auth, rr->error, sizeof(rr->error))) {
        rr->outcome = RO_ERROR;
        return;
    }
    for (bool reauthed = false;;) {
        char path[512] = "";
        Vec<char> body = {}, url = {};
        if (!auth.ad->build_request(t, o, path, sizeof(path), &body)) {
            rr->outcome = RO_ERROR;
            snprintf(rr->error, sizeof(rr->error), "Can't build the request: %s", path);
        } else {
            buf_printf(&url, "%s%s", auth.base, path);
            ReqSpec rq = { auth.ad, url.data, auth.headers.data, body.data, body.count, rp ? replay : nullptr, replay_n, accum };
            request_with_retry(s, &rq, rr);
        }
        vec_free(&url);
        vec_free(&body);
        // 401 before streaming: token accounts get one forced refresh and resend; anything else fails the turn.
        if (rp || reauthed || rr->outcome != RO_ERROR || rr->http_status != 401) break;
        reauthed = true;
        AccountAuth fresh = {};
        char err[512] = "";
        const bool again = account_auth_unauthorized(acc, &auth, &fresh, err, sizeof(err));
        account_auth_free(&auth);
        if (!again) {
            account_auth_free(&fresh);
            if (err[0]) {       // keep the provider's own message after ours
                char prov[sizeof(rr->error)];
                str_copy(prov, sizeof(prov), rr->error);
                snprintf(rr->error, sizeof(rr->error), prov[0] ? "%s: %s" : "%s", err, prov);
            }
            return;
        }
        auth = fresh;
        *rr = {};
    }
    account_auth_free(&auth);
}

void loop_run_requests(AgentSession* s) {
    // Native tools, then the session's MCP snapshot: the same list all session long (prompt caching).
    if (!s->parent && !s->mcp) s->mcp = mcp_hub_tools();
    ToolSpec native[SPECS_MAX];
    const u32 nnative = tools_specs(native, SPECS_MAX, 0);
    Vec<ToolSpec> specs = {};
    // Subagents keep the full tool list (including "task") so they share their parent's prompt-cache prefix;
    // recursive `task` calls are rejected at runtime in loop_tools.cpp / subagent_run.
    for (u32 i = 0; i < nnative; ++i) vec_push(&specs, native[i]);
    if (s->mcp && s->mcp->count) vec_append(&specs, s->mcp->specs, s->mcp->count);
    const u32 max_requests = s->parent ? SUB_REQUEST_MAX : TURN_REQUEST_MAX;
    u32 cut_loops = 0;
    bool compact_failed = false;
    for (u32 req_no = 0; !s->cancel; ++req_no) {
        if (req_no == max_requests) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Stopped: %u requests in one turn", max_requests);
            loop_fail(s, msg);
            break;
        }
        char model[96];
        u8 effort;
        loop_pick_model(s, model, sizeof(model), &effort);
        if (!model[0]) { loop_fail(s, "No model selected"); break; }
        ModelCaps scratch;
        const ModelCaps* caps = model_caps(s->cur.account.provider, model, &scratch);
        RequestOpts o = {};
        o.model = model;
        o.effort = model_effort(caps, effort);
        // The level the reply runs at: the model's documented default when none is sent.
        s->req_effort = o.effort != EFF_DEFAULT || !caps->effort_mask ? o.effort : caps->effort_default;
        o.system_cached = s->sys_cached.data ? s->sys_cached.data : "";
        o.system_rest = s->sys_rest.data ? s->sys_rest.data : "";
        o.system_dynamic = s->sys_dynamic.data ? s->sys_dynamic.data : "";
        o.tools = specs.data;
        o.tool_count = specs.count;
        o.flags = s->cur.web_search && (caps->flags & MF_WEB_SEARCH) ? REQ_WEB_SEARCH : 0;
        char cache_key[64];
        snprintf(cache_key, sizeof(cache_key), "ade:%s", s->header.project[0] ? s->header.project : "chats");
        o.cache_key = cache_key;
        ReqResult rr;
        loop_exchange(s, &s->tr, &o, nullptr, s->replay_sub, assistant_count(&s->tr) + 1, &rr);
        if (rr.outcome == RO_CANCELLED || rr.outcome == RO_ERROR) {
            end_failed(s, model, &rr);
            break;
        }
        const u32 m = commit_live(s, model, true, 0);
        if (m == ~0u) { loop_fail(s, "Out of memory"); break; }
        loop_auto_title(s);
        const u8 stop = s->tr.msgs.data[m].stop;
        const bool over = !s->parent && loop_over_threshold(s, m);
        if (has_calls(&s->tr, m)) {
            bool cut = false;
            if (!loop_run_tools(s, m, &cut)) break;
            if (cut && stop == STOP_MAX_TOKENS && ++cut_loops > 1) break;
            if (over && !compact_failed) {      // the context is nearly full: go on from a summary
                char err[600];
                if (!loop_compact(s, nullptr, true, err, sizeof(err))) {
                    if (s->cancel) break;
                    compact_failed = true;
                }
            }
            continue;
        }
        if (over) s->compact_due = true;
        if (stop == STOP_PAUSE) continue;
        break;
    }
    vec_free(&specs);
}

DWORD WINAPI loop_worker(void* p) {
    AgentSession* s = (AgentSession*)p;
    bool worked = false;                // ran more than a release (that one leaves the idle time as it was)
    for (;;) {
        AcquireSRWLockExclusive(&s->lock);
        if (!s->queue.count) {
            if (worked) loop_touch(s);  // the idle time starts when the work ends
            s->running = false;
            s->live_active = false;
            s->status.compacting = false;
            if (s->status.state != SS_ERROR) s->status.state = SS_IDLE;
            s->status.running_tool[0] = 0;
            ReleaseSRWLockExclusive(&s->lock);
            loop_wake(s, true);
            return 0;
        }
        PendingMsg* pm = s->queue.data[0];
        s->worker_starting = false;
        memmove(s->queue.data, s->queue.data + 1, (s->queue.count - 1) * sizeof(PendingMsg*));
        --s->queue.count;
        worked |= pm->kind != PM_RELEASE;
        if (pm->kind == PM_SETTINGS) {      // not a turn: the state stays as it is
            ReleaseSRWLockExclusive(&s->lock);
            harness_apply_settings(s);
            pending_free(pm);
            continue;
        }
        if (pm->kind == PM_RELEASE) {       // not a turn either
            ReleaseSRWLockExclusive(&s->lock);
            harness_release(s);
            pending_free(pm);
            continue;
        }
        const u32 from = s->tr.msgs.count;  // the worker is the transcript's only writer
        if (pm->kind == PM_NOTIFY) {        // a turn only when there is something to tell
            ReleaseSRWLockExclusive(&s->lock);
            run_notify(s);
            loop_watch_prs(s, from);
            pending_free(pm);
            continue;
        }
        s->status.queued = loop_queued_msgs(s);
        // Messages still queued after a stop were sent after it: they run.
        s->cancel = false;
        ResetEvent(s->cancel_ev);
        ++s->status.turn;
        s->status.state = SS_STREAMING;
        s->status.error[0] = 0;
        ReleaseSRWLockExclusive(&s->lock);
        loop_wake(s, true);
        run_turn(s, pm);
        loop_watch_prs(s, from, pm->watch_after.number ? &pm->watch_after : nullptr);
        pending_free(pm);
    }
}
