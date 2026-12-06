// Agent loop: sess_retry (no duplicate user message, failed partial dropped) and sess_rewind_preview.
#include "test_loop.h"
#include "agent/harness_models.h"
#include "test.h"
#include <windows.h>
#include <string.h>

static u32 count_of(const Vec<char>* v, const char* needle) {
    u32 n = 0;
    for (const char* p = v->data ? strstr(v->data, needle) : nullptr; p; p = strstr(p + 1, needle)) ++n;
    return n;
}

TEST(test_loop_retry_error, "loop: sess_retry after a 400 re-runs the turn without a new user message") {
    LoopEnv e;
    CHECK(lenv_init(&e, "retry2"));
    lsrv_push(e.srv, 400, nullptr, "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"bad thing\"}}");
    Vec<char> sse = {}, body = {}, txt = {};
    sse_answer(&sse, "worked this time");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(!sess_retry(s, &e.ctx));                          // nothing failed yet
    CHECK(sess_send(s, "unique-prompt-text", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_ERROR && lmsg_count(s) == 1);
    CHECK(sess_retry(s, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 2, "%u messages", lmsg_count(s));
    lmsg_text(s, 1, &txt);
    CHECK(lcontains(&txt, "worked this time"));
    CHECK(lsrv_requests(e.srv) == 2);
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECKF(count_of(&body, "unique-prompt-text") == 1, "prompt sent %u times", count_of(&body, "unique-prompt-text"));
    CHECK(!sess_retry(s, &e.ctx));                          // idle without error
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_retry_partial, "loop: sess_retry drops a failed partial response and its synthetic results") {
    LoopEnv e;
    CHECK(lenv_init(&e, "retry3"));
    Vec<char> sse = {}, body = {}, txt = {};
    sse_begin(&sse);
    sse_text(&sse, 0, "half-written-answer");
    sse_tool(&sse, 1, "toolu_half", "read", "{\"path\":\"x.txt\"}");
    buf_printf(&sse, "event: error\ndata: {\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"boom\"}}\n\n");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "clean answer");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "go", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_ERROR);
    CHECKF(lmsg_count(s) == 3, "%u messages", lmsg_count(s));   // user, partial assistant, synthetic results
    u32 gen0;
    sess_lock_read(s);
    gen0 = sess_status(s)->tr_gen;
    sess_unlock_read(s);
    CHECK(sess_retry(s, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 2, "%u messages", lmsg_count(s));
    lmsg_text(s, 1, &txt);
    CHECK(lcontains(&txt, "clean answer") && !lcontains(&txt, "half-written"));
    sess_lock_read(s);
    CHECK(sess_status(s)->tr_gen != gen0);
    sess_unlock_read(s);
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECK(!lcontains(&body, "half-written-answer") && !lcontains(&body, "toolu_half"));
    // Persisted the same way.
    char id[SESSION_ID_CAP];
    strcpy_s(id, sizeof(id), sess_header(s)->id);
    sess_close(s);
    s = sess_open(LOOP_PROJECT, id);
    CHECK(s && lmsg_count(s) == 2);
    if (s) sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_unauthorized, "loop: 401 on an API-key account fails the turn without a resend") {
    LoopEnv e;
    CHECK(lenv_init(&e, "unauth"));
    lsrv_push(e.srv, 401, nullptr, "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}");
    Vec<char> sse = {};
    sse_answer(&sse, "after fixing the key");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "hi", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    sess_lock_read(s);
    CHECKF(sess_status(s)->state == SS_ERROR && strstr(sess_status(s)->error, "(401)") && strstr(sess_status(s)->error, "invalid x-api-key"),
           "%s", sess_status(s)->error);
    sess_unlock_read(s);
    CHECK(lsrv_requests(e.srv) == 1);       // API keys: account_auth_unauthorized declines, no second request
    CHECK(sess_retry(s, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE && lmsg_count(s) == 2);
    sess_close(s);
    vec_free(&sse);
    lenv_free(&e);
}

TEST(test_loop_rewind_preview, "loop: sess_rewind_preview lists exactly the files a rewind restores") {
    LoopEnv e;
    CHECK(lenv_init(&e, "preview"));
    e.st.mode = PERM_AUTO_EDIT;
    CHECK(lenv_write(&e, "a.txt", "a0"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    Vec<char> sse = {};
    // Turn 1 writes a.txt; turn 2 writes b.txt (new) and a.txt again.
    sse_call(&sse, "toolu_1", "write", "{\"path\":\"a.txt\",\"content\":\"a1\"}");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "one");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse.count = 0;
    sse_begin(&sse);
    sse_tool(&sse, 0, "toolu_2", "write", "{\"path\":\"b.txt\",\"content\":\"b1\"}");
    sse_tool(&sse, 1, "toolu_3", "write", "{\"path\":\"a.txt\",\"content\":\"a2\"}");
    sse_end(&sse, "tool_use");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "two");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s, "first", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(sess_send(s, "second", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECKF(lmsg_count(s) == 8, "%u messages", lmsg_count(s));
    Vec<char> files = {};
    CHECK(sess_rewind_preview(s, 4, &files) == 2);          // before "second": b.txt and a.txt
    CHECK(files.data && strstr(files.data, "b.txt"));
    CHECK(files.data && strstr(files.data + strlen(files.data) + 1, "a.txt"));
    files.count = 0;
    CHECK(sess_rewind_preview(s, 0, &files) == 2);          // before "first": a.txt (once) and b.txt
    files.count = 0;
    CHECK(sess_rewind_preview(s, 8, &files) == 0);
    files.count = 0;
    const u32 n = sess_rewind_preview(s, 4, &files);
    Vec<char> report = {};
    CHECK(sess_rewind(s, 4, &report));
    u32 lines = 0;
    for (u32 i = 0; i < report.count; ++i) lines += report.data[i] == '\n';
    CHECKF(lines == n, "report %u lines, preview %u", lines, n);
    char text[64];
    CHECK(lenv_read(&e, "a.txt", text, sizeof(text)) && !strcmp(text, "a1"));
    CHECK(!lenv_read(&e, "b.txt", text, sizeof(text)));
    sess_close(s);
    vec_free(&sse);
    vec_free(&files);
    vec_free(&report);
    lenv_free(&e);
}

TEST(test_loop_unsend, "loop: rewinding/unsending drops the message from future LLM requests and clears harness state") {
    LoopEnv e;
    CHECK(lenv_init(&e, "unsend"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    Vec<char> sse = {}, body = {};
    sse_answer(&sse, "reply one");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "reply two");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "reply three");
    lsrv_push(e.srv, 200, nullptr, sse.data);

    CHECK(sess_send(s, "first prompt", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(sess_send(s, "secret unsent prompt", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lmsg_count(s) == 4);

    // Simulate a saved ACP harness session id beside checkpoints; rewind must clear it.
    hstore_save(sess_header(s)->id, e.acct.id, HARNESS_CLAUDE, "acp-sid-old");
    char sid[64] = "";
    CHECK(hstore_load(sess_header(s)->id, e.acct.id, HARNESS_CLAUDE, sid, sizeof(sid)));

    // Unsend the second user message (index 2).
    CHECK(sess_rewind(s, 2, nullptr));
    CHECK(lmsg_count(s) == 2);
    CHECK(!hstore_load(sess_header(s)->id, e.acct.id, HARNESS_CLAUDE, sid, sizeof(sid)));

    // Next message sent to the LLM must not see the unsent prompt or its reply.
    CHECK(sess_send(s, "replacement prompt", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lsrv_requests(e.srv) == 3);
    CHECK(lsrv_request(e.srv, 2, nullptr, &body));
    CHECK(lcontains(&body, "first prompt"));
    CHECK(lcontains(&body, "replacement prompt"));
    CHECK(!lcontains(&body, "secret unsent prompt"));
    CHECK(!lcontains(&body, "reply two"));

    // Rewinding back to message 0 clears auto-title so a new first prompt can re-title.
    CHECK(sess_rewind(s, 0, nullptr));
    CHECK(lmsg_count(s) == 0);
    CHECK(sess_header(s)->title[0] == 0);

    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}
