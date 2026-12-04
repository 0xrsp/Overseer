// Agent loop: stop reasons (pause_turn, max_tokens with a cut tool call) and attachments.
#include "test_loop.h"
#include "test.h"
#include <string.h>

TEST(test_loop_pause, "loop: pause_turn continues without a new user message") {
    LoopEnv e;
    CHECK(lenv_init(&e, "pause"));
    Vec<char> sse = {}, txt = {};
    sse_begin(&sse);
    sse_text(&sse, 0, "part one");
    sse_end(&sse, "pause_turn");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "part two");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "long task", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE && lsrv_requests(e.srv) == 2);
    CHECKF(lmsg_count(s) == 3, "%u messages", lmsg_count(s));
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "part two"));
    sess_close(s);
    vec_free(&sse);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_max_tokens_cut, "loop: max_tokens with a cut tool call → error result, one more request") {
    LoopEnv e;
    CHECK(lenv_init(&e, "cut"));
    Vec<char> sse = {}, body = {}, txt = {};
    sse_begin(&sse);
    buf_printf(&sse, "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":"
                     "{\"type\":\"tool_use\",\"id\":\"toolu_cut\",\"name\":\"write\",\"input\":{}}}\n\n"
                     "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":"
                     "{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"path\\\":\\\"big.txt\\\",\\\"content\\\":\\\"aaa\"}}\n\n");
    sse_end(&sse, "max_tokens");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "I'll write it in parts.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "write a big file", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 4, "%u messages", lmsg_count(s));
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "cut off"));
    CHECK(lsrv_request(e.srv, 1, nullptr, &body) && lcontains(&body, "cut off"));
    char text[16];
    CHECK(!lenv_read(&e, "big.txt", text, sizeof(text)));
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_attachments, "loop: text and image attachments become parts") {
    LoopEnv e;
    CHECK(lenv_init(&e, "attach"));
    Vec<char> sse = {}, body = {};
    sse_answer(&sse, "seen");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    Attachment att[2] = {};
    att[0].mime = "text/plain";
    att[0].text = "file body here";
    att[0].name = "notes.md";
    att[1].mime = "image/png";
    att[1].data_b64 = "iVBORw0KGgoAAAANSUhEUg==";
    att[1].name = "shot.png";
    CHECK(sess_send(s, nullptr, att, 2, &e.ctx));   // attachments alone are enough
    CHECK(lwait_done(s));
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    CHECK(t->msgs.count == 2 && t->msgs.data[0].part_count == 2);
    if (t->msgs.count == 2 && t->msgs.data[0].part_count == 2) {
        CHECK(tr_part(t, 0, 0)->kind == PART_TEXT && strstr(tr_s(t, tr_part(t, 0, 0)->text), "Attached file: notes.md"));
        CHECK(!strcmp(tr_s(t, tr_part(t, 0, 0)->name), "notes.md"));     // named: shown as an attachment chip
        CHECK(tr_part(t, 0, 1)->kind == PART_IMAGE && !strcmp(tr_s(t, tr_part(t, 0, 1)->name), "shot.png"));
    }
    CHECK(!strcmp(sess_header(s)->title, "notes.md"));     // no typed text: titled by the first attachment
    sess_unlock_read(s);
    CHECK(lsrv_request(e.srv, 0, nullptr, &body));
    CHECK(lcontains(&body, "file body here") && lcontains(&body, "\"type\":\"image\"") && lcontains(&body, "iVBORw0KGgoAAAANSUhEUg=="));
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}
