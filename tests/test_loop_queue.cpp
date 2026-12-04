// Agent loop: messages queued behind a running turn — listed, removed, sent now.
#include "test_loop.h"
#include "test.h"
#include <string.h>
#include <windows.h>

static bool live_started(AgentSession* s) {
    for (u32 t = 0; t < 3000; t += 5) {
        sess_lock_read(s);
        const StreamAccum* a = sess_live(s);
        const bool seen = a && a->count && a->blocks[0].text.data && strstr(a->blocks[0].text.data, "Working");
        sess_unlock_read(s);
        if (seen) return true;
        Sleep(5);
    }
    return false;
}

// Texts of the waiting items, "|"-joined.
static void queued_texts(AgentSession* s, char* out, u32 cap, u32* ids, u32 id_cap) {
    out[0] = 0;
    sess_lock_read(s);
    QueuedMsg m;
    for (u32 i = 0; sess_queued(s, i, &m); ++i) {
        if (i) strncat_s(out, cap, "|", _TRUNCATE);
        strncat_s(out, cap, m.text, _TRUNCATE);
        if (i < id_cap) ids[i] = m.id;
    }
    sess_unlock_read(s);
}

TEST(test_loop_queue, "loop: queued messages can be removed or sent now (interrupting the turn)") {
    LoopEnv e;
    CHECK(lenv_init(&e, "queue"));
    Vec<char> sse = {}, body = {}, txt = {};
    sse_begin(&sse);
    sse_text(&sse, 0, "Working on it");
    const u32 hold = sse.count;         // the first turn stalls mid-stream
    sse_end(&sse, "end_turn");
    lsrv_push(e.srv, 200, nullptr, sse.data, hold);
    sse_answer(&sse, "third done");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "first", nullptr, 0, &e.ctx));
    CHECK(live_started(s));

    char list[256];
    u32 ids[4] = {};
    queued_texts(s, list, sizeof(list), ids, 4);
    CHECKF(!list[0], "nothing waits behind the running turn, got '%s'", list);
    CHECK(sess_send(s, "msg-two", nullptr, 0, &e.ctx));
    CHECK(sess_send(s, "third", nullptr, 0, &e.ctx));
    CHECK(sess_compact(s, "keep the plan", &e.ctx));
    queued_texts(s, list, sizeof(list), ids, 4);
    CHECKF(!strcmp(list, "msg-two|third|keep the plan"), "queue '%s'", list);

    // Remove "msg-two" and the compaction; unknown ids do nothing.
    CHECK(sess_unqueue(s, ids[0]));
    CHECK(!sess_unqueue(s, ids[0]));
    CHECK(sess_unqueue(s, ids[2]));
    CHECK(!sess_send_now(s, 9999));
    queued_texts(s, list, sizeof(list), ids, 4);
    CHECKF(!strcmp(list, "third"), "queue '%s'", list);
    sess_lock_read(s);
    CHECK(sess_status(s)->queued == 1);
    sess_unlock_read(s);

    // "third" now: the first turn stops, "third" runs at once.
    CHECK(sess_send_now(s, ids[0]));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    queued_texts(s, list, sizeof(list), ids, 4);
    CHECK(!list[0]);
    CHECKF(lsrv_requests(e.srv) == 2, "%u requests", lsrv_requests(e.srv));
    CHECK(lsrv_request(e.srv, 1, nullptr, &body) && lcontains(&body, "third") && !lcontains(&body, "msg-two"));
    const u32 n = lmsg_count(s);
    CHECKF(n == 4, "%u messages", n);
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    if (t->msgs.count == 4) CHECK(t->msgs.data[1].role == ROLE_ASSISTANT && t->msgs.data[1].stop == STOP_CANCELLED);
    sess_unlock_read(s);
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "third"));
    lmsg_text(s, 3, &txt);
    CHECK(lcontains(&txt, "third done"));
    lsrv_release(e.srv);
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}
