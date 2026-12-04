// Waiting for the user on the worker: permission prompts and ask_user questions (answered by sess_answer_*).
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

u8 loop_ask_permission(AgentSession* s, const PermissionAsk* a, char* deny_msg, u32 cap) {
    if (cap) deny_msg[0] = 0;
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

bool loop_ask_question(AgentSession* s, const QuestionAsk* q, Vec<char>* answer) {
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
