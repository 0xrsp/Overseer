// Subagents (task tool): inner loop on the scripted server, result + usage on the parent, permission prompts on
// the parent, no recursion, parallel runs, stop.
#include "test_loop.h"
#include "test.h"
#include <windows.h>
#include <string.h>

static void push_answer(LoopEnv* e, const char* text, u32 hold_at = ~0u) {
    Vec<char> sse = {};
    sse_answer(&sse, text);
    lsrv_push(e->srv, 200, nullptr, sse.data, hold_at);
    vec_free(&sse);
}

static void push_call(LoopEnv* e, const char* id, const char* name, const char* args) {
    Vec<char> sse = {};
    sse_call(&sse, id, name, args);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    vec_free(&sse);
}

TEST(test_subagent_basic, "subagent: task runs an inner loop, returns its final text, books usage") {
    LoopEnv e;
    CHECK(lenv_init(&e, "sub-basic"));
    CHECK(lenv_write(&e, "notes.txt", "secret-content-42\n"));
    push_call(&e, "toolu_task1", "task", "{\"description\":\"look around\",\"prompt\":\"Find what notes.txt holds\"}");
    push_call(&e, "toolu_r", "read", "{\"path\":\"notes.txt\"}");
    push_answer(&e, "CHILD-RESULT: it holds 42");
    push_answer(&e, "Parent done");
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "delegate it", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE);
    CHECK(lsrv_requests(e.srv) == 4);
    Vec<char> body = {}, txt = {};
    CHECK(lsrv_request(e.srv, 0, nullptr, &body) && lcontains(&body, "\"name\":\"task\""));
    body.count = 0;
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECK(lcontains(&body, "You are a subagent") && lcontains(&body, "Find what notes.txt holds"));
    CHECK(lcontains(&body, "\"name\":\"task\"") && lcontains(&body, "\"name\":\"read\"")); // keeps full tools for prompt caching
    CHECK(!lcontains(&body, "delegate it"));            // its own context only
    body.count = 0;
    CHECK(lsrv_request(e.srv, 2, nullptr, &body) && lcontains(&body, "secret-content-42"));
    body.count = 0;
    CHECK(lsrv_request(e.srv, 3, nullptr, &body) && lcontains(&body, "CHILD-RESULT: it holds 42"));
    CHECK(lcontains(&body, "subagent \\\"look around\\\": 2 requests, 1 tool call (read 1)"));
    CHECKF(lmsg_count(s) == 4, "%u messages", lmsg_count(s));
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "CHILD-RESULT"));
    sess_lock_read(s);
    CHECK(sess_status(s)->usage_total.input == 400 && sess_status(s)->usage_total.output == 80);
    const Transcript* sub = sess_subagent(s, "toolu_task1");
    CHECK(sub && sub->msgs.count == 4);
    CHECK(!sess_subagent(s, "nope"));
    sess_unlock_read(s);
    sess_close(s);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_subagent_permission, "subagent: its permission prompt shows on the parent; allow writes the file") {
    LoopEnv e;
    CHECK(lenv_init(&e, "sub-perm"));
    push_call(&e, "toolu_task2", "task", "{\"description\":\"write it\",\"prompt\":\"Write w.txt\"}");
    push_call(&e, "toolu_w", "write", "{\"path\":\"w.txt\",\"content\":\"from child\"}");
    push_answer(&e, "wrote it");
    push_answer(&e, "all done");
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "go", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION, 8000));
    sess_lock_read(s);
    const PermissionAsk* a = sess_permission(s);
    CHECK(a && !strcmp(a->tool, "write") && strstr(a->why, "subagent") && strstr(a->why, "write it"));
    sess_unlock_read(s);
    sess_answer_permission(s, PANS_ALLOW, nullptr);
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE);
    char text[64];
    CHECK(lenv_read(&e, "w.txt", text, sizeof(text)) && !strcmp(text, "from child"));
    Vec<char> files = {};
    CHECK(sess_changed_files(s, &files) == 1);          // checkpointed in the parent's session
    sess_close(s);
    vec_free(&files);
    lenv_free(&e);
}

TEST(test_subagent_no_recursion, "subagent: a task call inside a subagent is refused") {
    LoopEnv e;
    CHECK(lenv_init(&e, "sub-rec"));
    push_call(&e, "toolu_task3", "task", "{\"description\":\"outer\",\"prompt\":\"Do it\"}");
    push_call(&e, "toolu_inner", "task", "{\"description\":\"inner\",\"prompt\":\"Nested\"}");
    push_answer(&e, "gave up nesting");
    push_answer(&e, "fine");
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "go", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE && lsrv_requests(e.srv) == 4);
    Vec<char> body = {};
    CHECK(lsrv_request(e.srv, 2, nullptr, &body) && lcontains(&body, "Subagents can't start subagents"));
    sess_close(s);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_subagent_parallel, "subagent: two task calls run at the same time") {
    LoopEnv e;
    CHECK(lenv_init(&e, "sub-par"));
    Vec<char> sse = {};
    sse_begin(&sse);
    sse_tool(&sse, 0, "toolu_p1", "task", "{\"description\":\"one\",\"prompt\":\"First\"}");
    sse_tool(&sse, 1, "toolu_p2", "task", "{\"description\":\"two\",\"prompt\":\"Second\"}");
    sse_end(&sse, "tool_use");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    push_answer(&e, "PAR-DONE", 40);        // the first child's answer stalls...
    push_answer(&e, "PAR-DONE");
    push_answer(&e, "both finished");
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "go", nullptr, 0, &e.ctx));
    bool both = false;          // ...while the second child's request still arrives
    for (u32 t = 0; t < 5000 && !both; t += 5) {
        both = lsrv_requests(e.srv) >= 3;
        if (!both) Sleep(5);
    }
    CHECK(both);
    SubagentInfo subs[8];       // one child waits on the held answer; the other may have finished already
    bool listed = false;
    for (u32 t = 0; t < 5000 && !listed; t += 5) {
        sess_lock_read(s);
        listed = sess_subagents(s, subs, 8) == 2;
        sess_unlock_read(s);
        if (!listed) Sleep(5);
    }
    CHECK(listed);
    sess_lock_read(s);
    CHECK(sess_subagents(s, subs, 8) == 2 && subs[0].state == SUB_RUNNING);      // running ones first
    CHECK(!strcmp(subs[0].desc, "one") || !strcmp(subs[0].desc, "two"));
    SubagentView v;
    CHECK(sess_subagent_lock(s, subs[0].call_id, &v) && v.running && v.locked && v.tr && v.tr->msgs.count >= 1);
    sess_subagent_unlock(&v);
    CHECK(!sess_subagent_lock(s, "toolu_nope", &v));
    sess_unlock_read(s);
    lsrv_release(e.srv);
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE && lsrv_requests(e.srv) == 4);
    Vec<char> txt = {};
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "toolu_p1") && lcontains(&txt, "toolu_p2"));
    const char* first = strstr(txt.data, "PAR-DONE");
    CHECK(first && strstr(first + 1, "PAR-DONE"));
    sess_lock_read(s);
    CHECK(sess_subagent(s, "toolu_p1") && sess_subagent(s, "toolu_p2"));
    CHECK(sess_subagents(s, subs, 8) == 2 && subs[0].state == SUB_DONE && subs[1].state == SUB_DONE);
    CHECK(subs[0].end_ms >= subs[0].start_ms && subs[0].start_ms);
    CHECK(sess_subagent_lock(s, "toolu_p2", &v) && !v.running && !v.locked && v.tr->msgs.count >= 2);
    sess_subagent_unlock(&v);
    sess_unlock_read(s);
    sess_close(s);
    vec_free(&sse);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_subagent_stop, "subagent: stopping the parent stops the subagent") {
    LoopEnv e;
    CHECK(lenv_init(&e, "sub-stop"));
    push_call(&e, "toolu_task4", "task", "{\"description\":\"slow\",\"prompt\":\"Take long\"}");
    push_answer(&e, "never seen", 30);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "go", nullptr, 0, &e.ctx));
    for (u32 t = 0; t < 5000 && lsrv_requests(e.srv) < 2; t += 5) Sleep(5);
    CHECK(lsrv_requests(e.srv) == 2);
    Sleep(50);
    sess_stop(s);
    CHECK(lwait_done(s, 5000));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 3, "%u messages", lmsg_count(s));
    Vec<char> txt = {};
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "Cancelled"));
    lsrv_release(e.srv);
    sess_close(s);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_subagent_rewind_prunes, "subagent: rewinding drops finished subruns whose task call was removed") {
    LoopEnv e;
    CHECK(lenv_init(&e, "sub-rewind"));
    push_call(&e, "toolu_rw1", "task", "{\"description\":\"first\",\"prompt\":\"Say hi\"}");
    push_answer(&e, "hi");
    push_answer(&e, "done");
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "run task", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 8000));
    SubagentInfo subs[4];
    sess_lock_read(s);
    CHECK(sess_subagents(s, subs, 4) == 1);
    sess_unlock_read(s);
    CHECK(sess_rewind(s, 0, nullptr));
    sess_lock_read(s);
    CHECK(sess_subagents(s, subs, 4) == 0);
    CHECK(!sess_subagent(s, "toolu_rw1"));
    sess_unlock_read(s);
    sess_close(s);
    lenv_free(&e);
}
