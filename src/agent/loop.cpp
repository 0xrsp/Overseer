// The worker: one thread per running session. Takes queued user messages one by one and runs each turn:
// request → stream → commit → tools → request ... until the model stops, the user stops it or an error ends it.
#include "acct/accounts.h"
#include "acct/usage.h"
#include "agent/cost.h"
#include "agent/loop_internal.h"
#include "agent/account_auth.h"
#include "agent/harness.h"
#include "agent/replay.h"
#include "core/json.h"
#include "core/str.h"
#include "core/timer.h"
#include "llm/models.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 TURN_REQUEST_MAX = 200;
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
// books its usage. Returns the message index or ~0u.
u32 commit_live(AgentSession* s, const char* model, bool complete, u8 force_stop) {
    const Account* acc = &s->cur.account;
    AcquireSRWLockExclusive(&s->lock);
    StreamAccum* a = s->live;
    if (force_stop && (a->stop == STOP_NONE || a->stop == STOP_ERROR)) a->stop = force_stop;
    if (!a->model[0]) str_copy(a->model, sizeof(a->model), model);
    const u32 m = complete || a->count ? accum_commit(a, &s->tr, acc->provider, acc->id) : ~0u;
    const Usage u = a->usage;
    const u64 cost = cost_micro_usd(acc->provider, a->model, &u);
    usage_accumulate(&s->status.usage_total, &u);
    s->status.cost_micro_usd += cost;
    accum_free(a);
    s->live_active = false;
    ReleaseSRWLockExclusive(&s->lock);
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

// The model for the next request: session setting, else the account default, else the provider's first model.
void pick_model(AgentSession* s, char* out, u32 cap, u8* effort) {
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

// Request with retries. The accum holds the response (or what streamed before the failure).
void request_with_retry(AgentSession* s, const ReqSpec* rq, ReqResult* rr) {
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
        accum_free(s->live);        // the partial response of a failed attempt is dropped
        s->live_active = false;
        ReleaseSRWLockExclusive(&s->lock);
        loop_wake(s, true);
        if (loop_wait_cancel(s, (u32)(delay * 1000.0))) break;
    }
    if (s->cancel) rr->outcome = RO_CANCELLED;
}

void run_requests(AgentSession* s) {
    const Account* acc = &s->cur.account;
    char replay[1024];
    const bool rp = replay_dir_for(acc, replay, sizeof(replay));
    const ProviderAdapter* replay_ad = rp ? provider_adapter(acc->provider) : nullptr;
    if (rp && !replay_ad) replay_ad = provider_adapter(PROV_ANTHROPIC);   // the recording's format decides later
    if (rp && !replay_ad) { loop_fail(s, "No adapter for this account's provider"); return; }
    ToolSpec specs[SPECS_MAX];
    const u32 nspecs = tools_specs(specs, SPECS_MAX, 0);    // the same list all session long (prompt caching)

    u32 cut_loops = 0;
    for (u32 req_no = 0; !s->cancel; ++req_no) {
        if (req_no == TURN_REQUEST_MAX) { loop_fail(s, "Stopped: 200 requests in one turn"); break; }
        char model[96];
        u8 effort;
        pick_model(s, model, sizeof(model), &effort);
        if (!model[0]) { loop_fail(s, "No model selected"); break; }
        // Auth per request: tokens (Sign in with ChatGPT) may need a refresh during a long turn.
        AccountAuth auth = {};
        if (rp) {
            auth.ad = replay_ad;
        } else {
            char aerr[256];
            if (!account_auth(acc, &auth, aerr, sizeof(aerr))) { loop_fail(s, aerr); break; }
        }
        const ProviderAdapter* ad = auth.ad;
        ModelCaps scratch;
        const ModelCaps* caps = model_caps(acc->provider, model, &scratch);
        RequestOpts o = {};
        o.model = model;
        o.effort = model_effort(caps, effort);
        o.system_cached = s->sys_cached.data ? s->sys_cached.data : "";
        o.system_rest = s->sys_rest.data ? s->sys_rest.data : "";
        o.tools = specs;
        o.tool_count = nspecs;
        o.flags = s->cur.web_search && (caps->flags & MF_WEB_SEARCH) ? REQ_WEB_SEARCH : 0;
        o.cache_key = s->header.id;
        char path[512] = "";
        Vec<char> body = {};
        if (!ad->build_request(&s->tr, &o, path, sizeof(path), &body)) {
            vec_free(&body);
            account_auth_free(&auth);
            char msg[600];
            snprintf(msg, sizeof(msg), "Can't build the request: %s", path);
            loop_fail(s, msg);
            break;
        }
        Vec<char> url = {};
        buf_printf(&url, "%s%s", auth.base, path);
        ReqSpec rq = { ad, url.data, auth.headers.data, body.data, body.count, rp ? replay : nullptr, assistant_count(&s->tr) + 1 };
        ReqResult rr;
        request_with_retry(s, &rq, &rr);
        vec_free(&url);
        vec_free(&body);
        account_auth_free(&auth);

        if (rr.outcome == RO_CANCELLED) {
            commit_live(s, model, false, STOP_CANCELLED);
            loop_close_calls(s, "Cancelled by the user");
            break;
        }
        if (rr.outcome == RO_ERROR) {
            commit_live(s, model, false, STOP_ERROR);
            loop_close_calls(s, "Interrupted: the request failed");
            loop_fail(s, rr.error);
            break;
        }
        const u32 m = commit_live(s, model, true, 0);
        if (m == ~0u) { loop_fail(s, "Out of memory"); break; }
        loop_auto_title(s);
        const u8 stop = s->tr.msgs.data[m].stop;
        if (has_calls(&s->tr, m)) {
            bool cut = false;
            if (!loop_run_tools(s, m, &cut)) break;
            if (cut && stop == STOP_MAX_TOKENS && ++cut_loops > 1) break;
            continue;
        }
        if (stop == STOP_PAUSE) continue;
        break;
    }
}

void run_turn(AgentSession* s, PendingMsg* pm) {
    if (s->have_cur) turn_free(&s->cur);
    s->cur = pm->ctx;
    s->have_cur = true;
    pm->ctx = {};

    Vec<char> note = {};
    loop_prompt_prepare(s, &s->cur, &note);
    loop_repair(s);
    char model[96];
    u8 effort;
    pick_model(s, model, sizeof(model), &effort);
    add_switch_notice(s, model);

    AcquireSRWLockExclusive(&s->lock);
    const u32 m = turn_add_user_msg(&s->tr, pm, note.data, note.data ? (u32)strlen(note.data) : 0);
    ReleaseSRWLockExclusive(&s->lock);
    vec_free(&note);
    if (m == ~0u) { loop_fail(s, "Out of memory"); return; }
    loop_persist(s, m);
    loop_wake(s, true);
    // Harness accounts (Claude Code / Codex / Antigravity over ACP) run the turn in the vendor's agent instead of
    // the native request loop (agent/harness.h).
    char replay[8];
    if (s->cur.account.kind == ACCT_HARNESS && !replay_dir_for(&s->cur.account, replay, sizeof(replay))) harness_run_turn(s);
    else run_requests(s);
}

}  // namespace

DWORD WINAPI loop_worker(void* p) {
    AgentSession* s = (AgentSession*)p;
    for (;;) {
        AcquireSRWLockExclusive(&s->lock);
        if (!s->queue.count) {
            s->running = false;
            s->live_active = false;
            if (s->status.state != SS_ERROR) s->status.state = SS_IDLE;
            s->status.running_tool[0] = 0;
            ReleaseSRWLockExclusive(&s->lock);
            loop_wake(s, true);
            return 0;
        }
        PendingMsg* pm = s->queue.data[0];
        memmove(s->queue.data, s->queue.data + 1, (s->queue.count - 1) * sizeof(PendingMsg*));
        --s->queue.count;
        s->status.queued = s->queue.count;
        // Messages still queued after a stop were sent after it: they run.
        s->cancel = false;
        ResetEvent(s->cancel_ev);
        ++s->status.turn;
        s->status.state = SS_STREAMING;
        s->status.error[0] = 0;
        ReleaseSRWLockExclusive(&s->lock);
        loop_wake(s, true);
        run_turn(s, pm);
        pending_free(pm);
    }
}
