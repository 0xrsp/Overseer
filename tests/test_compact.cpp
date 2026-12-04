// Compaction (agent/compact.h): pure helpers, then the loop: automatic mid-turn and at the next turn, manual with
// a focus, failure, persistence + archive, checkpoint turns and todos across a compaction.
#include "test_loop.h"
#include "agent/compact.h"
#include "agent/loop_files.h"
#include "core/json.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

TEST(test_compact_pure, "compact: threshold, request text, summary message + marker, user count") {
    Usage u = {};
    u.input = 700;
    u.cache_read = 100;
    u.output = 60;
    CHECK(compact_over(&u, 1000));
    u.output = 40;
    CHECK(!compact_over(&u, 1000));
    CHECK(!compact_over(&u, 0));
    CHECK(compact_budget(0) > 0 && compact_budget(1000000) <= 3u * 1024 * 1024 && compact_budget(1000) >= 32 * 1024);

    Transcript t = {};
    u32 m = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, m, "first-request: fix the parser");
    m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    Part* th = tr_add_part(&t, m, PART_THINKING);
    th->text = tr_str(&t, "secret-thinking");
    tr_add_text(&t, m, "Looking.");
    tr_add_tool_call(&t, m, "toolu_1", "read", "{\"path\":\"src/parse.c\"}");
    m = tr_add_msg(&t, ROLE_USER);
    Vec<char> big = {};
    for (u32 i = 0; i < 1000; ++i) buf_append(&big, "0123456789", 10);
    tr_add_tool_result(&t, m, "toolu_1", big.data, big.count, false);
    tr_add_notice(&t, m, "ui-only-notice");
    m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    tr_add_text(&t, m, "last-words");

    Vec<char> out = {};
    compact_request_text(&t, t.msgs.count, "the parser", 1u << 20, &out);
    CHECK(lcontains(&out, "Summarize the conversation") && lcontains(&out, "<conversation>") && lcontains(&out, "</conversation>"));
    CHECK(lcontains(&out, "focus on: the parser"));
    CHECK(lcontains(&out, "### User\nfirst-request") && lcontains(&out, "[tool call read: {\"path\":\"src/parse.c\"}]"));
    CHECK(lcontains(&out, "[tool result of read]") && lcontains(&out, "more bytes cut") && lcontains(&out, "last-words"));
    CHECK(!lcontains(&out, "secret-thinking") && !lcontains(&out, "ui-only-notice"));
    out.count = 0;
    compact_request_text(&t, t.msgs.count, nullptr, 2000, &out);       // too long: the middle is left out
    CHECK(lcontains(&out, "first-request") && lcontains(&out, "last-words") && lcontains(&out, "left out here"));
    CHECK(!lcontains(&out, "focus on"));

    Transcript nt = {};
    CompactMarker mk = {};
    mk.users = 5;
    mk.messages = 9;
    mk.archive = "pre-compact-1.jsonl";
    mk.focus = "";
    mk.todos_json = "[{\"content\":\"step one\",\"status\":\"in_progress\"}]";
    const char* sum = "The user wants X.";
    CHECK(compact_build(&nt, sum, (u32)strlen(sum), 7, &mk, true) == 0);
    CHECK(nt.msgs.count == 1 && nt.msgs.data[0].role == ROLE_USER && nt.msgs.data[0].part_count == 2);
    const Part* n0 = tr_part(&nt, 0, 0);
    const Part* n1 = tr_part(&nt, 0, 1);
    CHECK(n0->kind == PART_NOTICE && !strcmp(tr_s(&nt, n0->id), COMPACT_MARKER_ID) && strstr(tr_s(&nt, n0->text), "9 earlier messages"));
    CHECK(n1->kind == PART_TEXT && !strncmp(tr_s(&nt, n1->text), COMPACT_SUMMARY_HEAD, strlen(COMPACT_SUMMARY_HEAD)));
    CHECK(strstr(tr_s(&nt, n1->text), "The user wants X.") && strstr(tr_s(&nt, n1->text), "Continue where it left off"));
    JsonDoc d = {};
    CHECK(compact_marker_parse(&nt, 0, &d));
    u64 v = 0;
    CHECK(json_u64(&d, json_get(&d, 0, "users"), &v) && v == 5);
    CHECK(!strcmp(json_str(&d, json_get(&d, 0, "archive")), "pre-compact-1.jsonl"));
    CHECK(json_kind(&d, json_get(&d, 0, "todos")) == JSON_ARRAY);
    json_free(&d);
    CHECK(compact_user_count(&nt, 0) == 0 && compact_user_count(&nt, 1) == 6);
    m = tr_add_msg(&nt, ROLE_USER);
    tr_add_text(&nt, m, "next");
    CHECK(compact_user_count(&nt, 2) == 7);
    CHECK(compact_user_count(&t, t.msgs.count) == 2);
    CHECK(!compact_marker_parse(&t, 0, &d));
    json_free(&d);

    // Hostile marker: bad JSON / huge users never break the count.
    Transcript h = {};
    m = tr_add_msg(&h, ROLE_USER);
    Part* hp = tr_add_part(&h, m, PART_NOTICE);
    hp->id = tr_str(&h, COMPACT_MARKER_ID);
    hp->args = tr_str(&h, "{\"users\":99999999999}");
    CHECK(compact_user_count(&h, 1) == 1);
    tr_free(&h);
    tr_free(&t);
    tr_free(&nt);
    vec_free(&out);
    vec_free(&big);
}

// Finds the n-th request whose body contains `needle`; ~0u when none.
static u32 find_request(LoopSrv* srv, const char* needle, Vec<char>* body) {
    for (u32 i = 0; i < lsrv_requests(srv); ++i) {
        body->count = 0;
        if (lsrv_request(srv, i, nullptr, body) && lcontains(body, needle)) return i;
    }
    return ~0u;
}

TEST(test_compact_auto_mid_turn, "compact: over 85% mid-turn → summary request, transcript restarts, archive kept") {
    LoopEnv e;
    CHECK(lenv_init(&e, "compact-mid"));
    CHECK(lenv_write(&e, "notes.txt", "secret-content-42\n"));
    Vec<char> sse = {}, body = {}, txt = {};
    sse_call_usage(&sse, "toolu_c1", "read", "{\"path\":\"notes.txt\"}", 900000);
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "SUMMARY-TEXT: the user wants to know what notes.txt holds (secret-content-42).");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "It holds 42.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "original-prompt: what is in notes.txt?", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE);
    CHECK(lsrv_requests(e.srv) == 3);
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECK(lcontains(&body, "<conversation>") && lcontains(&body, "original-prompt") && lcontains(&body, "secret-content-42"));
    CHECK(!lcontains(&body, "\"tools\""));
    body.count = 0;
    CHECK(lsrv_request(e.srv, 2, nullptr, &body));
    CHECK(lcontains(&body, "[Summary of the earlier conversation]") && lcontains(&body, "SUMMARY-TEXT"));
    CHECK(lcontains(&body, "Continue where it left off"));
    CHECK(!lcontains(&body, "toolu_c1") && !lcontains(&body, "original-prompt"));
    CHECKF(lmsg_count(s) == 2, "%u messages", lmsg_count(s));
    char id[SESSION_ID_CAP];
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    CHECK(t->msgs.data[0].role == ROLE_USER && tr_part(t, 0, 0)->kind == PART_NOTICE);
    CHECK(t->msgs.data[1].role == ROLE_ASSISTANT);
    CHECK(!sess_status(s)->compacting && sess_status(s)->tr_gen > 0);
    CHECK(sess_status(s)->usage_total.input >= 900000 + 200);     // the summary request is booked too
    JsonDoc d = {};
    CHECK(compact_marker_parse(t, 0, &d));
    u64 users = 0, msgs = 0;
    CHECK(json_u64(&d, json_get(&d, 0, "users"), &users) && users == 2);
    CHECK(json_u64(&d, json_get(&d, 0, "messages"), &msgs) && msgs == 3);
    CHECK(!strcmp(json_str(&d, json_get(&d, 0, "archive")), "pre-compact-1.jsonl"));
    json_free(&d);
    sess_unlock_read(s);
    strcpy_s(id, sizeof(id), sess_header(s)->id);
    sess_close(s);

    // On disk: the session restarts at the summary; the archive holds the full history.
    s = sess_open(LOOP_PROJECT, id);
    CHECK(s && lmsg_count(s) == 2);
    if (s) {
        lmsg_text(s, 0, &txt);
        CHECK(lcontains(&txt, "SUMMARY-TEXT"));
        sess_close(s);
    }
    char archive[1024];
    CHECK(loop_archive_path(id, "pre-compact-1.jsonl", archive, sizeof(archive)));
    u32 len = 0;
    char* text = test_read_file(archive, &len);
    CHECK(text && strstr(text, "original-prompt") && strstr(text, "toolu_c1") && strstr(text, "secret-content-42"));
    free(text);
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_compact_next_turn, "compact: over 85% at the end of a turn → compacted before the next one (also after reopen)") {
    LoopEnv e;
    CHECK(lenv_init(&e, "compact-next"));
    Vec<char> sse = {}, body = {};
    sse_answer_usage(&sse, "first answer", 900000);
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "SUMMARY-2");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "second answer");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "first-prompt", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lmsg_count(s) == 2 && lsrv_requests(e.srv) == 1);    // nothing compacted yet
    char id[SESSION_ID_CAP];
    strcpy_s(id, sizeof(id), sess_header(s)->id);
    sess_close(s);
    s = sess_open(LOOP_PROJECT, id);
    CHECK(s);
    CHECK(sess_send(s, "second-prompt", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE && lsrv_requests(e.srv) == 3);
    CHECK(lsrv_request(e.srv, 1, nullptr, &body) && lcontains(&body, "<conversation>") && lcontains(&body, "first-prompt"));
    CHECK(!lcontains(&body, "second-prompt"));
    body.count = 0;
    CHECK(lsrv_request(e.srv, 2, nullptr, &body) && lcontains(&body, "SUMMARY-2") && lcontains(&body, "second-prompt"));
    CHECK(!lcontains(&body, "first-prompt") && !lcontains(&body, "Continue where it left off"));
    CHECKF(lmsg_count(s) == 3, "%u messages", lmsg_count(s));
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_compact_manual, "compact: sess_compact with a focus; nothing to compact; failure keeps the transcript") {
    LoopEnv e;
    CHECK(lenv_init(&e, "compact-manual"));
    Vec<char> sse = {}, body = {}, txt = {};
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(!sess_compact(s, nullptr, &e.ctx));                  // empty session
    sse_answer(&sse, "hello back");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s, "hello", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    // Failure first: the transcript stays, the error says why.
    lsrv_push(e.srv, 400, nullptr, "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"nope\"}}");
    CHECK(sess_compact(s, "the parser", &e.ctx));
    CHECK(lwait_done(s));
    sess_lock_read(s);
    CHECKF(sess_status(s)->state == SS_ERROR && strstr(sess_status(s)->error, "Compaction failed") && strstr(sess_status(s)->error, "nope"),
           "%s", sess_status(s)->error);
    CHECK(!sess_status(s)->compacting);
    sess_unlock_read(s);
    CHECK(lmsg_count(s) == 2);
    // Then it works.
    sse_answer(&sse, "MANUAL-SUMMARY");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_compact(s, "the parser", &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE && lmsg_count(s) == 1);
    CHECK(find_request(e.srv, "focus on: the parser", &body) == 1);     // the failed attempt
    body.count = 0;
    CHECK(lsrv_requests(e.srv) == 3 && lsrv_request(e.srv, 2, nullptr, &body) && lcontains(&body, "focus on: the parser"));
    lmsg_text(s, 0, &txt);
    CHECK(lcontains(&txt, "focus: the parser") && lcontains(&txt, "MANUAL-SUMMARY"));
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_compact_checkpoints_todos, "compact: checkpoint turns stay monotonic, todos survive a reopen") {
    LoopEnv e;
    CHECK(lenv_init(&e, "compact-cp"));
    e.st.mode = PERM_AUTO_EDIT;
    CHECK(lenv_write(&e, "old.txt", "old0"));
    CHECK(lenv_write(&e, "new.txt", "new0"));
    Vec<char> sse = {}, files = {};
    sse.count = 0;
    sse_begin(&sse);
    sse_tool(&sse, 0, "toolu_w", "write", "{\"path\":\"old.txt\",\"content\":\"old1\"}");
    sse_tool(&sse, 1, "toolu_t", "todo_write", "{\"todos\":[{\"content\":\"keep me\",\"status\":\"in_progress\"}]}");
    sse_end(&sse, "tool_use");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "done one");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "CP-SUMMARY");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_call(&sse, "toolu_w2", "write", "{\"path\":\"new.txt\",\"content\":\"new1\"}");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "done two");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "one", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(sess_compact(s, nullptr, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lmsg_count(s) == 1);
    CHECK(sess_send(s, "two", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECKF(lmsg_count(s) == 5, "%u messages", lmsg_count(s));
    // Rewinding to before "two" restores only new.txt (old.txt's write belongs to the summarized part).
    CHECK(sess_rewind_preview(s, 1, &files) == 1 && files.data && strstr(files.data, "new.txt"));
    CHECK(sess_rewind(s, 1, nullptr));
    char text[64];
    CHECK(lenv_read(&e, "new.txt", text, sizeof(text)) && !strcmp(text, "new0"));
    CHECK(lenv_read(&e, "old.txt", text, sizeof(text)) && !strcmp(text, "old1"));
    char id[SESSION_ID_CAP];
    strcpy_s(id, sizeof(id), sess_header(s)->id);
    sess_close(s);
    s = sess_open(LOOP_PROJECT, id);
    CHECK(s);
    if (s) {
        sess_lock_read(s);
        const TodoList* td = sess_todos(s);
        CHECK(td->count == 1 && !strcmp(td->items[0].content, "keep me") && td->items[0].status == TODO_IN_PROGRESS);
        sess_unlock_read(s);
        sess_close(s);
    }
    vec_free(&sse);
    vec_free(&files);
    lenv_free(&e);
}
