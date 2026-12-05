// A harness agent's ask_user (agent/session.h sess_ask_*): the question state machine on a session that pretends a
// harness turn runs (no worker, no agent).
#include "agent/loop_internal.h"
#include "test.h"
#include "zc/str.h"
#include <string.h>

namespace {
struct FakeTurn {
    AgentSession* s;
    int conn;                   // stands in for the HarnessConn (never dereferenced here)
};
}  // namespace

static void turn_start(FakeTurn* f) {
    AgentSession* s = f->s;
    s->running = true;
    s->cancel = false;
    s->harness = &f->conn;
    s->cur.account.kind = ACCT_HARNESS;
    ++s->status.turn;
    s->status.state = SS_STREAMING;
}

static QuestionAsk question(const char* text) {
    QuestionAsk q = {};
    str_copy(q.question, sizeof(q.question), text);
    return q;
}

static bool showing(AgentSession* s, const char* text) {
    const QuestionAsk* q = sess_question(s);
    return q && !strcmp(q->question, text);
}

TEST(test_ask_ext_flow, "agent: harness ask_user pending, resume, answer") {
    FakeTurn f = {};
    f.s = loop_session_alloc();
    CHECK(f.s);
    if (!f.s) return;
    AgentSession* s = f.s;
    u32 id = 0, id2 = 0;
    bool resumed = false;
    QuestionAsk q = question("Deploy now?");
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_NO_TURN);
    turn_start(&f);
    s->harness = nullptr;
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_NATIVE);
    turn_start(&f);

    // shown, still pending after a "timeout", resumed by the same text
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_PENDING && id && !resumed);
    CHECK(showing(s, "Deploy now?"));
    Vec<char> ans = {};
    CHECK(sess_ask_poll(s, id, &ans) == SASK_PENDING);
    CHECK(sess_ask_begin(s, &q, &id2, &resumed) == SASK_PENDING && resumed && id2 == id);
    // answered between calls: the state is back at once, the next poll collects it
    sess_answer_question(s, "yes");
    CHECK(s->status.state == SS_STREAMING && !s->answered);
    CHECK(sess_ask_poll(s, id, &ans) == SASK_ANSWERED);
    CHECK(ans.count == 3 && !memcmp(ans.data, "yes", 3));
    CHECK(sess_ask_poll(s, id, &ans) == SASK_STOPPED);

    // waits for a permission prompt to close before it shows
    ans.count = 0;
    s->status.state = SS_PERMISSION;
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_PENDING && !resumed);
    CHECK(s->status.state == SS_PERMISSION);
    CHECK(sess_ask_poll(s, id, &ans) == SASK_PENDING && s->status.state == SS_PERMISSION);
    s->status.state = SS_STREAMING;
    CHECK(sess_ask_poll(s, id, &ans) == SASK_PENDING && showing(s, "Deploy now?"));

    // a prompt covering it, then another question: it takes the screen slot
    s->status.state = SS_PERMISSION;            // ask_permission saved SS_QUESTION
    QuestionAsk q2 = question("Which branch?");
    CHECK(sess_ask_begin(s, &q2, &id2, &resumed) == SASK_PENDING && id2 != id && !resumed);
    CHECK(sess_ask_poll(s, id, &ans) == SASK_REPLACED);
    sess_answer_question(s, "ignored");         // not on screen: nothing happens
    CHECK(sess_ask_poll(s, id2, &ans) == SASK_PENDING);
    s->status.state = SS_QUESTION;              // the prompt closed
    CHECK(showing(s, "Which branch?"));
    sess_answer_question(s, "dev");
    CHECK(s->status.state == SS_STREAMING);
    CHECK(sess_ask_poll(s, id2, &ans) == SASK_ANSWERED && ans.count == 3 && !memcmp(ans.data, "dev", 3));

    // Stop withdraws it and restores the state
    ans.count = 0;
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_PENDING && showing(s, "Deploy now?"));
    sess_stop(s);
    CHECK(s->status.state == SS_STREAMING && !sess_question(s));
    CHECK(sess_ask_poll(s, id, &ans) == SASK_STOPPED);
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_NO_TURN);

    // the turn ends: stale; the next turn asks afresh
    turn_start(&f);
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_PENDING);
    s->status.state = SS_IDLE;                  // what the worker does at the end
    s->running = false;
    CHECK(sess_ask_poll(s, id, &ans) == SASK_STOPPED);
    turn_start(&f);
    CHECK(sess_ask_begin(s, &q, &id, &resumed) == SASK_PENDING);
    turn_start(&f);                             // next turn while it was pending
    CHECK(sess_ask_begin(s, &q, &id2, &resumed) == SASK_PENDING && !resumed && id2 != id);
    CHECK(sess_ask_poll(s, id, &ans) == SASK_REPLACED);
    CHECK(ans.count == 0);

    vec_free(&ans);
    s->harness = nullptr;
    s->running = false;
    loop_session_free(s);
}
