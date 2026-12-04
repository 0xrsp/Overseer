// Agent loop (agent/session.h) against a scripted provider on 127.0.0.1: answers, tool calls, retries, errors,
// stop, persistence.
#include "test_loop.h"
#include "core/timer.h"
#include "test.h"
#include <windows.h>
#include <string.h>

TEST(test_loop_plain, "loop: plain answer, title, usage, request shape") {
    LoopEnv e;
    CHECK(lenv_init(&e, "plain"));
    Vec<char> sse = {}, head = {}, body = {}, txt = {};
    sse_answer(&sse, "Hello there!");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    CHECK(!sess_send(s, "", nullptr, 0, &e.ctx));
    CHECK(sess_send(s, "Say hello\nplease", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 2, "%u messages", lmsg_count(s));
    lmsg_text(s, 1, &txt);
    CHECK(lcontains(&txt, "Hello there!"));
    sess_lock_read(s);
    CHECK(!strcmp(sess_header(s)->title, "Say hello"));
    CHECK(sess_status(s)->usage_total.output == 20 && sess_status(s)->usage_total.input == 100);
    CHECK(sess_status(s)->cost_micro_usd > 0);
    CHECK(sess_status(s)->turn == 1);
    sess_unlock_read(s);
    CHECK(lsrv_request(e.srv, 0, &head, &body));
    CHECK(lcontains(&head, "POST /v1/messages"));
    CHECK(lcontains(&head, "x-api-key: sk-ant-loop-test"));
    CHECK(lcontains(&body, "\"model\":\"claude-opus-5-5\""));
    CHECK(lcontains(&body, "Say hello"));
    CHECK(lcontains(&body, "\"name\":\"read\"") && lcontains(&body, "\"name\":\"ask_user\""));
    sess_close(s);
    vec_free(&sse);
    vec_free(&head);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_tools_persist, "loop: parallel read calls → results → answer; reopen") {
    LoopEnv e;
    CHECK(lenv_init(&e, "tools"));
    CHECK(lenv_write(&e, "notes.txt", "secret-content-42\n"));
    Vec<char> sse = {}, body = {}, txt = {};
    sse_begin(&sse);
    sse_text(&sse, 0, "Let me look.");
    sse_tool(&sse, 1, "toolu_a", "read", "{\"path\":\"notes.txt\"}");
    sse_tool(&sse, 2, "toolu_b", "read", "{\"path\":\"missing.txt\"}");
    sse_end(&sse, "tool_use");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "The note says 42.");
    lsrv_push(e.srv, 200, nullptr, sse.data);

    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "What's in notes.txt?", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 4, "%u messages", lmsg_count(s));
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "secret-content-42"));
    const char* a = strstr(txt.data, "toolu_a"), *b = strstr(txt.data, "toolu_b");
    CHECK(a && b && a < b);     // call order kept
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    CHECK(t->msgs.data[2].part_count == 2);
    CHECK(!(tr_part(t, 2, 0)->flags & PF_ERROR) && (tr_part(t, 2, 1)->flags & PF_ERROR));
    sess_unlock_read(s);
    CHECK(lsrv_requests(e.srv) == 2);
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECK(lcontains(&body, "\"tool_result\"") && lcontains(&body, "secret-content-42"));

    char id[SESSION_ID_CAP];
    strcpy_s(id, sizeof(id), sess_header(s)->id);
    sess_close(s);
    s = sess_open(LOOP_PROJECT, id);
    CHECK(s);
    if (s) {
        CHECK(lmsg_count(s) == 4);
        lmsg_text(s, 3, &txt);
        CHECK(lcontains(&txt, "The note says 42."));
        sess_lock_read(s);
        CHECK(sess_status(s)->usage_total.output == 40);
        CHECK(!strcmp(sess_header(s)->title, "What's in notes.txt?"));
        sess_unlock_read(s);
        CHECK(sess_settings(s).mode == PERM_ASK && !strcmp(sess_settings(s).model, LOOP_MODEL));
        sess_close(s);
    }
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_retry, "loop: 529 overloaded → retry → answer") {
    LoopEnv e;
    CHECK(lenv_init(&e, "retry"));
    Vec<char> sse = {}, txt = {};
    lsrv_push(e.srv, 529, "retry-after-ms: 30\r\n", "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"Overloaded\"}}");
    sse_answer(&sse, "after retry");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    const f64 t0 = timer_now();
    CHECK(sess_send(s, "hi", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECKF(timer_now() - t0 < 1.5, "took %.2f s", timer_now() - t0);
    CHECK(lstate(s) == SS_IDLE);
    CHECK(lsrv_requests(e.srv) == 2);
    lmsg_text(s, 1, &txt);
    CHECK(lmsg_count(s) == 2 && lcontains(&txt, "after retry"));
    sess_close(s);
    vec_free(&sse);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_error, "loop: 400 → SS_ERROR, no retry; next send works") {
    LoopEnv e;
    CHECK(lenv_init(&e, "error"));
    lsrv_push(e.srv, 400, nullptr, "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"bad thing\"}}");
    Vec<char> sse = {};
    sse_answer(&sse, "fine now");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "hi", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    sess_lock_read(s);
    CHECK(sess_status(s)->state == SS_ERROR);
    CHECKF(strstr(sess_status(s)->error, "bad thing"), "error: %s", sess_status(s)->error);
    sess_unlock_read(s);
    CHECK(lsrv_requests(e.srv) == 1);
    CHECK(lmsg_count(s) == 1);
    CHECK(sess_send(s, "again", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE && lmsg_count(s) == 3);
    sess_close(s);
    vec_free(&sse);
    lenv_free(&e);
}

static bool live_has_text(AgentSession* s, const char* needle) {
    sess_lock_read(s);
    const StreamAccum* a = sess_live(s);
    bool found = false;
    for (u32 i = 0; a && i < a->count && !found; ++i) found = a->blocks[i].text.data && strstr(a->blocks[i].text.data, needle);
    sess_unlock_read(s);
    return found;
}

TEST(test_loop_stop, "loop: stop mid-stream keeps a valid transcript") {
    LoopEnv e;
    CHECK(lenv_init(&e, "stop"));
    Vec<char> sse = {}, txt = {};
    sse_begin(&sse);
    sse_text(&sse, 0, "Partial answer");
    sse_tool(&sse, 1, "toolu_cut", "read", "{\"path\":\"x.txt\"}");
    const u32 hold = sse.count;         // the stream stalls before message_delta
    sse_end(&sse, "tool_use");
    lsrv_push(e.srv, 200, nullptr, sse.data, hold);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "go", nullptr, 0, &e.ctx));
    bool seen = false;
    for (u32 t = 0; t < 3000 && !seen; t += 5) {
        seen = live_has_text(s, "Partial");
        if (!seen) Sleep(5);
    }
    CHECK(seen);
    Sleep(30);
    sess_stop(s);
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 3, "%u messages", lmsg_count(s));
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    if (t->msgs.count == 3) {
        CHECK(t->msgs.data[1].role == ROLE_ASSISTANT && t->msgs.data[1].stop == STOP_CANCELLED);
        CHECK(t->msgs.data[2].role == ROLE_USER);
        const Part* r = tr_part(t, 2, 0);
        CHECK(r->kind == PART_TOOL_RESULT && (r->flags & PF_ERROR) && !strcmp(tr_s(t, r->id), "toolu_cut"));
    }
    sess_unlock_read(s);
    lmsg_text(s, 1, &txt);
    CHECK(lcontains(&txt, "Partial answer"));
    lsrv_release(e.srv);
    // The session continues normally afterwards.
    sse_answer(&sse, "next");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s, "continue", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE && lmsg_count(s) == 5);
    sess_close(s);
    vec_free(&sse);
    vec_free(&txt);
    lenv_free(&e);
}
