// Waiting for the user on the worker: permission prompts and ask_user questions (answered by sess_answer_*), and
// the questions harness agents ask through the ade MCP server (sess_ask_*: polled, not waited for here).
// A subagent's prompts show on its parent session (the one the UI has open).
#include "agent/loop_internal.h"
#include "zc/json.h"
#include "zc/str.h"
#include <string.h>

bool loop_wait_cancel(AgentSession* s, u32 ms) {
    if (s->cancel) return true;
    WaitForSingleObject(s->cancel_ev, ms);
    return s->cancel;
}

// Waits for answer_ev (true) or a stop (false), flushing coalesced wakes.
static bool wait_answer(AgentSession* s) {
    HANDLE hs[2] = { s->answer_ev, s->cancel_ev };
    for (;;) {
        if (s->cancel) return false;
        AcquireSRWLockShared(&s->lock);
        const bool answered = s->answered;
        ReleaseSRWLockShared(&s->lock);
        if (answered) return true;
        WaitForMultipleObjects(2, hs, FALSE, 250);
    }
}

// Subagents ask through their parent's UI state, one prompt at a time (parallel subagents queue on ask_cs).
static AgentSession* asker_begin(AgentSession* s) {
    AgentSession* r = loop_root(s);
    if (r != s) EnterCriticalSection(&r->ask_cs);
    return r;
}

static void asker_end(AgentSession* s, AgentSession* r) {
    if (r != s) LeaveCriticalSection(&r->ask_cs);
}

static u8 ask_permission(AgentSession* s, const PermissionAsk* a, char* deny_msg, u32 cap);
static bool ask_question(AgentSession* s, const QuestionAsk* q, Vec<char>* answer);

u8 loop_ask_permission(AgentSession* s, const PermissionAsk* a, char* deny_msg, u32 cap) {
    if (cap) deny_msg[0] = 0;
    AgentSession* r = asker_begin(s);
    const u8 ans = s->cancel ? (u8)PANS_DENY : ask_permission(r, a, deny_msg, cap);
    asker_end(s, r);
    return ans;
}

bool loop_ask_question(AgentSession* s, const QuestionAsk* q, Vec<char>* answer) {
    AgentSession* r = asker_begin(s);
    const bool got = !s->cancel && ask_question(r, q, answer);
    asker_end(s, r);
    return got;
}

static u8 ask_permission(AgentSession* s, const PermissionAsk* a, char* deny_msg, u32 cap) {
    AcquireSRWLockExclusive(&s->lock);
    s->perm = *a;
    s->answered = false;
    s->deny_msg[0] = 0;
    const u8 prev = s->status.state;
    s->status.state = SS_PERMISSION;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);

    u8 answer = PANS_DENY;
    const bool got = wait_answer(s);
    AcquireSRWLockExclusive(&s->lock);
    if (got) {
        answer = s->perm_answer;
        str_copy(deny_msg, cap, s->deny_msg);
    }
    s->answered = false;
    s->status.state = prev;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
    return answer;
}

static bool ask_question(AgentSession* s, const QuestionAsk* q, Vec<char>* answer) {
    AcquireSRWLockExclusive(&s->lock);
    s->question = *q;
    s->answered = false;
    s->answer_text.count = 0;
    const u8 prev = s->status.state;
    s->status.state = SS_QUESTION;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);

    const bool got = wait_answer(s);
    AcquireSRWLockExclusive(&s->lock);
    if (got) buf_append(answer, s->answer_text.data ? s->answer_text.data : "", s->answer_text.count);
    s->answered = false;
    s->status.state = prev;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
    return got;
}

// ---- ask_user of a harness agent (sess_ask_*) ----
// The agent's ACP prompt is in flight while it asks: the worker sits in harness wait_turn with SS_STREAMING and
// changes the state only for permission prompts (saved / restored around them) and at the turn's end (loop.cpp).
// So the question goes on screen only from a running state, and a turn boundary makes it stale (no restore needed:
// the worker set the state then).

static void xask_clear(ExtAsk* x) {
    x->id = 0;
    x->shown = false;
    x->answered = false;
    x->answer.count = 0;
}

static bool xask_stale(const AgentSession* s) {
    return !s->running || s->cancel || s->xask.turn != s->status.turn;
}

// Puts the pending question on screen when nothing else is there. True when it did.
static bool xask_show(AgentSession* s) {
    ExtAsk* x = &s->xask;
    if (!x->id || x->shown || x->answered) return false;
    if (s->status.state != SS_STREAMING && s->status.state != SS_TOOLS) return false;
    s->question = x->q;
    x->prev = s->status.state;
    s->status.state = SS_QUESTION;
    x->shown = true;
    return true;
}

void loop_xask_withdraw(AgentSession* s) {
    ExtAsk* x = &s->xask;
    if (x->id && x->shown && s->status.state == SS_QUESTION) s->status.state = x->prev;
    xask_clear(x);
}

bool loop_xask_answer(AgentSession* s, const char* answer, u32 len) {
    ExtAsk* x = &s->xask;
    if (!x->id || !x->shown || x->answered || s->status.state != SS_QUESTION) return false;
    x->answer.count = 0;
    buf_append(&x->answer, answer, len);
    x->answered = true;
    x->shown = false;
    s->status.state = x->prev;
    return true;
}

u8 sess_ask_begin(AgentSession* s, const QuestionAsk* q, u32* id, bool* resumed) {
    *id = 0;
    *resumed = false;
    u8 r = SASK_PENDING;
    bool wake = false;
    AcquireSRWLockExclusive(&s->lock);
    ExtAsk* x = &s->xask;
    if (!s->running || s->cancel) {
        r = SASK_NO_TURN;
    } else if (!s->harness || s->cur.account.kind != ACCT_HARNESS) {
        // Read as flags under the lock (both are the worker's; stable while its turn runs, like sess_release_agent's
        // look at s->harness). A conn left over from an earlier harness turn doesn't make a native turn one.
        r = SASK_NATIVE;
    } else {
        const bool live = x->id && !xask_stale(s);
        if (live && !strcmp(x->q.question, q->question)) {
            *resumed = true;
        } else {
            // A different question takes the place of a live one; one covered by a permission prompt hands over its
            // screen slot (the prompt restores SS_QUESTION when it closes, now showing this one).
            const bool keep_slot = live && x->shown;
            const u8 prev = x->prev;
            xask_clear(x);
            x->q = *q;
            x->id = ++x->seq ? x->seq : ++x->seq;
            x->turn = s->status.turn;
            if (keep_slot) {
                x->shown = true;
                x->prev = prev;
                s->question = *q;
                wake = true;
            }
        }
        *id = x->id;
        wake |= xask_show(s);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (wake) loop_wake(s, true);
    return r;
}

u8 sess_ask_poll(AgentSession* s, u32 id, Vec<char>* answer) {
    u8 r = SASK_PENDING;
    bool wake = false;
    AcquireSRWLockExclusive(&s->lock);
    ExtAsk* x = &s->xask;
    if (!id || x->id != id) {
        r = x->id && !xask_stale(s) ? (u8)SASK_REPLACED : (u8)SASK_STOPPED;
    } else if (xask_stale(s)) {
        xask_clear(x);
        r = SASK_STOPPED;
    } else if (x->answered) {
        buf_append(answer, x->answer.data ? x->answer.data : "", x->answer.count);
        xask_clear(x);
        r = SASK_ANSWERED;
    } else {
        wake = xask_show(s);
    }
    ReleaseSRWLockExclusive(&s->lock);
    if (wake) loop_wake(s, true);
    return r;
}
