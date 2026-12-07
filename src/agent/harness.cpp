// Harness turns (agent/harness.h): one prompt per user message on the session's worker, permission prompts in
// between, stop → session/cancel, agent exit → SS_ERROR with its stderr tail (the next turn starts it again).
#include "acct/harness_detect.h"
#include "agent/harness_internal.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 CANCEL_WAIT_MS = 10000;          // after session/cancel, then the agent is restarted
constexpr u32 CLOSED_GRACE_MS = 3000;          // the agent exited but the prompt answer hasn't failed yet
constexpr u32 STDERR_TAIL = 600;

struct PromptCtx {
    HarnessConn* c;
    u32 seq;
};

void prompt_done(void* user, u8 stop, const char* error, const AcpTurnUsage* usage) {
    PromptCtx* p = (PromptCtx*)user;
    HarnessConn* c = p->c;
    AcquireSRWLockExclusive(&c->lock);
    if (p->seq == c->turn_seq) {
        c->stop = stop;
        str_copy(c->stop_err, sizeof(c->stop_err), error ? error : "");
        if (usage && usage->has) c->turn_usage = *usage;
        SetEvent(c->done_ev);
    }
    ReleaseSRWLockExclusive(&c->lock);
    free(p);
}

void destroy(AgentSession* s) {
    HarnessConn* c = (HarnessConn*)s->harness;
    s->harness = nullptr;
    if (!c) return;
    hconn_close(c);
    free(c);
    hevents_ext_jobs_killed(s, tr_now_ms());    // its process tree ended with it (no ev_closed for our own close)
}

// The last lines of the agent's stderr (UTF-8 safe cut), for error messages.
void stderr_tail(HarnessConn* c, char* out, u32 cap) {
    out[0] = 0;
    if (!c->client) return;
    Vec<char> log = {};
    acp_stderr(c->client, &log);
    u32 n = log.count;
    while (n && (log.data[n - 1] == '\n' || log.data[n - 1] == '\r' || log.data[n - 1] == ' ')) --n;
    u32 start = n > STDERR_TAIL ? n - STDERR_TAIL : 0;
    while (start < n && ((u8)log.data[start] & 0xC0) == 0x80) ++start;
    u32 o = 0;
    for (u32 i = start; i < n && o + 1 < cap; ++i) out[o++] = log.data[i] == '\r' ? ' ' : log.data[i];
    out[o] = 0;
    vec_free(&log);
}

// The agent's option for an answer: the "once" kind, its "always" kind only when the agent offers nothing else.
u8 option_for(const AcpPermissionRequest* r, u8 answer) {
    static const u8 ALLOW[] = { ACP_ALLOW_ONCE, ACP_ALLOW_ALWAYS };
    static const u8 DENY[] = { ACP_REJECT_ONCE, ACP_REJECT_ALWAYS };
    const u8* want = answer == PANS_ALLOW ? ALLOW : DENY;
    for (u32 k = 0; k < 2; ++k)
        for (u32 i = 0; i < r->option_count; ++i)
            if (r->options[i].kind == want[k]) return (u8)i;
    return 0xFF;
}

// The user switched the mode during the turn: the agent gets it now (it decides what it asks about).
void apply_mode_change(HarnessConn* c) {
    AgentSession* s = c->s;
    AcquireSRWLockExclusive(&s->lock);
    const bool changed = s->mode_changed;
    s->mode_changed = false;
    ReleaseSRWLockExclusive(&s->lock);
    if (!changed || c->closed) return;
    Vec<char> notices = {};
    hconn_apply_settings(c, &notices, true);
    if (notices.count) hevents_notice(c, notices.data);
    vec_free(&notices);
}

bool full_access(AgentSession* s) {
    AcquireSRWLockShared(&s->lock);
    const bool full = s->settings.mode == PERM_FULL;
    ReleaseSRWLockShared(&s->lock);
    return full;
}

// Shows one queued permission request and answers the agent (allowed without asking in Full mode: the agent may
// still ask when it was in another mode, or refused the switch). False when the user stopped the turn.
bool ask_permission(HarnessConn* c, const HarnessPerm* p) {
    AgentSession* s = c->s;
    if (full_access(s)) {
        AcquireSRWLockExclusive(&c->lock);
        c->perm_showing = 0;
        ReleaseSRWLockExclusive(&c->lock);
        const u8 opt = option_for(&p->req, PANS_ALLOW);
        acp_permission_respond(c->client, p->token, opt == 0xFF ? nullptr : p->req.options[opt].id);
        return true;
    }
    PermissionAsk a = {};
    str_copy(a.tool, sizeof(a.tool), p->kind);
    snprintf(a.summary, sizeof(a.summary), "%s%s%s", p->title[0] ? p->title : p->kind, p->detail[0] ? ": " : "", p->detail);
    snprintf(a.why, sizeof(a.why), "%s asks before this %s.", harness_name(c->harness), p->kind);
    Vec<char> args = {};
    JsonWriter w;
    jw_init(&w, &args);
    jw_obj_begin(&w);
    jw_key(&w, "title");
    jw_str(&w, p->title);
    jw_key(&w, "kind");
    jw_str(&w, p->kind);
    if (p->detail[0]) {
        jw_key(&w, "detail");
        jw_str(&w, p->detail);
    }
    jw_obj_end(&w);
    str_copy(a.args_json, sizeof(a.args_json), args.data ? args.data : "{}");
    vec_free(&args);

    char deny[512];
    const u8 answer = loop_ask_permission(s, &a, deny, sizeof(deny));
    AcquireSRWLockExclusive(&c->lock);
    c->perm_showing = 0;
    ReleaseSRWLockExclusive(&c->lock);
    if (s->cancel) return false;        // session/cancel answers it "cancelled"
    apply_mode_change(c);               // switched while the prompt showed: the agent goes on in the new mode
    const u8 opt = option_for(&p->req, answer);
    acp_permission_respond(c->client, p->token, opt == 0xFF ? nullptr : p->req.options[opt].id);
    return true;
}

// Context for the first prompt of a new ACP session: instructions without another channel, and a recap.
void first_context(HarnessConn* c, Vec<char>* out) {
    out->count = 0;
    AgentSession* s = c->s;
    if (c->deliver_context) {
        Vec<char> instr = {};
        hprompt_instructions(&s->cur, c->harness, &instr);
        if (instr.count) {
            buf_printf(out, "<instructions>\n");
            buf_append(out, instr.data, instr.count);
            buf_printf(out, "</instructions>\n");
        }
        vec_free(&instr);
    }
    if (c->need_recap) {
        Vec<char> recap = {};
        hprompt_recap(&s->tr, &recap);
        if (recap.count) buf_append(out, recap.data, recap.count);
        vec_free(&recap);
    }
}

enum TurnEnd : u8 { TE_DONE, TE_CANCEL_TIMEOUT, TE_CLOSED };

// Waits for the prompt to end, showing permission requests meanwhile. Sends session/cancel on stop.
u8 wait_turn(HarnessConn* c) {
    AgentSession* s = c->s;
    HANDLE hs[3] = { c->done_ev, c->perm_ev, s->cancel_ev };
    bool cancel_sent = false;
    f64 cancel_at = 0, closed_at = 0;
    for (;;) {
        const DWORD r = WaitForMultipleObjects(3, hs, FALSE, 100);
        loop_wake_flush(s);
        if (r == WAIT_OBJECT_0) return TE_DONE;
        if (WaitForSingleObject(c->done_ev, 0) == WAIT_OBJECT_0) return TE_DONE;
        if (!s->cancel) {
            apply_mode_change(c);
            HarnessPerm p;
            while (!s->cancel && hevents_take_perm(c, &p)) ask_permission(c, &p);
        }
        if (s->cancel && !cancel_sent) {
            cancel_sent = true;
            cancel_at = timer_now();
            acp_cancel(c->client, c->sid);
        }
        if (cancel_sent && timer_now() - cancel_at > CANCEL_WAIT_MS / 1000.0) return TE_CANCEL_TIMEOUT;
        if (c->closed) {
            if (!closed_at) closed_at = timer_now();
            else if (timer_now() - closed_at > CLOSED_GRACE_MS / 1000.0) return TE_CLOSED;
        }
    }
}

}  // namespace

// The agent says nothing about the commands it put in the background (only JetBrains AIR clients get those events),
// but they are shells in its job; MCP servers and the agent itself aren't shells.
static bool bg_work_running(AgentSession* s, const HarnessConn* c) {
    static const char* const SHELLS[] = { "bash.exe", "sh.exe", "zsh.exe", "fish.exe", "powershell.exe", "pwsh.exe" };
    bool sub_running = false;
    AcquireSRWLockShared(&s->lock);
    for (u32 i = 0; i < s->subruns.count && !sub_running; ++i)
        if (s->subruns.data[i]->state == SUB_RUNNING) sub_running = true;
    ReleaseSRWLockShared(&s->lock);
    return sub_running || acp_runs_any(c->client, SHELLS, ARRAY_COUNT(SHELLS));
}

bool harness_running(AgentSession* s) {
    const HarnessConn* c = (const HarnessConn*)s->harness;
    const Account* acc = &s->cur.account;
    if (!c || c->account != acc->id || c->harness != acc->harness || !c->client || c->closed || !acp_alive(c->client))
        return false;
    if (c->hide_peregrine != s->cur.hide_peregrine && acp_agent_info(c->client)->load_session && !bg_work_running(s, c))
        return false;       // Peregrine MCP toggled: reconnect and session/load with the updated MCP servers
    return true;
}

void harness_run_turn(AgentSession* s) {
    const Account* acc = &s->cur.account;
    // Another account / harness, or the agent is gone: start over (the ACP session is loaded again when possible).
    if (s->harness && !harness_running(s)) destroy(s);
    HarnessConn* c = (HarnessConn*)s->harness;
    if (!c) {
        c = (HarnessConn*)calloc(1, sizeof(HarnessConn));
        if (!c) {
            loop_fail(s, "Out of memory");
            return;
        }
        s->harness = c;
        loop_set_state(s, SS_STREAMING);
        char err[1024];
        if (!hconn_open(s, c, err, sizeof(err))) {
            char tail[STDERR_TAIL + 1];
            stderr_tail(c, tail, sizeof(tail));
            char msg[1700];
            snprintf(msg, sizeof(msg), "%s%s%s", err, tail[0] ? "\nAgent output: " : "", tail);
            hrun_note_error(acc->harness, err);
            destroy(s);
            loop_fail(s, msg);
            return;
        }
    }
    if (s->cancel) return;
    AcquireSRWLockExclusive(&s->lock);
    s->mode_changed = false;        // applied with the rest just below
    ReleaseSRWLockExclusive(&s->lock);
    Vec<char> notices = {};
    hconn_apply_settings(c, &notices);

    Vec<char> context = {};
    if (c->first_prompt) first_context(c, &context);
    Vec<AcpBlock> blocks = {};
    Vec<char*> keep = {};
    hprompt_blocks(c, &s->tr, context.data, &blocks, &keep);
    if (!blocks.count) {
        AcpBlock b = {};
        b.type = ACP_TEXT;
        b.text = "(empty message)";
        vec_push(&blocks, b);
    }

    hevents_turn_begin(c);
    if (notices.count) hevents_notice(c, notices.data);     // refused settings show at the top of the reply
    vec_free(&notices);
    loop_set_state(s, SS_STREAMING);
    PromptCtx* pc = (PromptCtx*)malloc(sizeof(PromptCtx));
    AcquireSRWLockExclusive(&c->lock);
    const u32 seq = ++c->turn_seq;
    c->stop = ACP_STOP_ERROR;
    c->stop_err[0] = 0;
    ResetEvent(c->done_ev);
    ReleaseSRWLockExclusive(&c->lock);
    char err[700] = "";
    bool sent = false;
    if (pc) {
        pc->c = c;
        pc->seq = seq;
        sent = acp_prompt_async_ex(c->client, c->sid, blocks.data, blocks.count, prompt_done, pc, err, sizeof(err));
        if (!sent) free(pc);
    }
    vec_free(&blocks);
    vec_free(&context);
    for (u32 i = 0; i < keep.count; ++i) free(keep.data[i]);
    vec_free(&keep);
    if (sent) c->first_prompt = false;

    const u8 end = sent ? wait_turn(c) : (u8)TE_CLOSED;
    AcquireSRWLockExclusive(&c->lock);
    ++c->turn_seq;          // a late answer of this prompt is ignored
    u8 stop = c->stop;
    if (end == TE_DONE) str_copy(err, sizeof(err), c->stop_err);
    else if (end == TE_CLOSED && !err[0]) str_copy(err, sizeof(err), c->closed ? c->closed_why : "the agent stopped answering");
    const bool closed = c->closed;
    ReleaseSRWLockExclusive(&c->lock);
    if (end == TE_CANCEL_TIMEOUT) stop = ACP_STOP_CANCELLED;
    else if (end == TE_CLOSED) stop = ACP_STOP_ERROR;
    if (s->cancel && stop != ACP_STOP_ERROR) stop = ACP_STOP_CANCELLED;

    char model[128], effort[64];
    hconn_model(c, model, sizeof(model));
    hconn_effort(c, effort, sizeof(effort));
    hevents_commit(c, model, acp_stop_reason(stop), harness_effort_from_value(effort));
    loop_auto_title(s);
    if (stop == ACP_STOP_ERROR && !s->cancel) {
        char tail[STDERR_TAIL + 1];
        stderr_tail(c, tail, sizeof(tail));
        char msg[1800];
        snprintf(msg, sizeof(msg), "%s: %s%s%s", harness_name(c->harness), err[0] ? err : "the turn failed", tail[0] ? "\nAgent output: " : "", tail);
        hrun_note_error(c->harness, msg);
        if (closed || !acp_alive(c->client)) destroy(s);
        loop_fail(s, msg);
        return;
    }
    if (end == TE_CANCEL_TIMEOUT) destroy(s);       // it ignored session/cancel: the next turn starts a fresh agent
    hrun_note_error(acc->harness, "");
}

void harness_session_close(AgentSession* s) {
    destroy(s);
}

bool harness_release(AgentSession* s) {
    HarnessConn* c = (HarnessConn*)s->harness;
    if (!c) return false;
    // An agent that can't load its session again would continue from a recap only: it stays.
    if (c->client && !c->closed && acp_alive(c->client) &&
        (!acp_agent_info(c->client)->load_session || bg_work_running(s, c)))
        return false;
    destroy(s);
    return true;
}

void harness_apply_settings(AgentSession* s) {
    HarnessConn* c = (HarnessConn*)s->harness;
    if (!c || !c->client || c->closed || !acp_alive(c->client)) return;
    Vec<char> notices = {};
    hconn_apply_settings(c, &notices);
    if (notices.count) {        // no reply to put them in: a notice row of their own
        AcquireSRWLockExclusive(&s->lock);
        const u32 m = tr_add_msg(&s->tr, ROLE_USER, PROV_NONE, c->account);
        if (m != ~0u) tr_add_notice(&s->tr, m, notices.data);
        ReleaseSRWLockExclusive(&s->lock);
        if (m != ~0u) loop_persist(s, m);
    }
    vec_free(&notices);
    loop_wake(s, true);
}
