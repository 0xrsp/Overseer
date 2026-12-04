// Waiting for the user on the worker: permission prompts and ask_user questions (answered by sess_answer_*).
// A subagent's prompts show on its parent session (the one the UI has open).
#include "agent/loop_internal.h"
#include "core/json.h"
#include "core/str.h"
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
