// Agent loop: permission prompts, ask_user, checkpoints + rewind.
#include "test_loop.h"
#include "test.h"
#include <windows.h>
#include <string.h>

static void push_call(LoopEnv* e, const char* id, const char* name, const char* args, const char* answer) {
    Vec<char> sse = {};
    sse_call(&sse, id, name, args);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    sse_answer(&sse, answer);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    vec_free(&sse);
}

TEST(test_loop_permission, "loop: permission ask → allow once / always / deny") {
    LoopEnv e;
    CHECK(lenv_init(&e, "perm"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    char text[256];
    Vec<char> body = {}, txt = {};

    // allow once
    push_call(&e, "toolu_w1", "write", "{\"path\":\"a.txt\",\"content\":\"one\"}", "written");
    CHECK(sess_send(s, "write a", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION));
    sess_lock_read(s);
    const PermissionAsk* ask = sess_permission(s);
    CHECK(ask && !strcmp(ask->tool, "write"));
    CHECKF(ask && !strcmp(ask->summary, "write: a.txt"), "summary %s", ask ? ask->summary : "");
    CHECK(ask && ask->always_rule[0] && strstr(ask->args_json, "\"one\""));
    sess_unlock_read(s);
    CHECK(!lenv_read(&e, "a.txt", text, sizeof(text)));
    sess_answer_permission(s, PANS_ALLOW_ONCE, nullptr);
    CHECK(lwait_done(s));
    CHECK(lenv_read(&e, "a.txt", text, sizeof(text)) && !strcmp(text, "one"));
    CHECK(!sess_take_new_rule(s, text, sizeof(text)));

    // always: the rule comes back for the app and later calls don't ask
    push_call(&e, "toolu_w2", "write", "{\"path\":\"a.txt\",\"content\":\"two\"}", "written again");
    CHECK(sess_send(s, "write a again", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION));
    sess_answer_permission(s, PANS_ALLOW_ALWAYS, nullptr);
    CHECK(lwait_done(s));
    CHECK(lenv_read(&e, "a.txt", text, sizeof(text)) && !strcmp(text, "two"));
    CHECK(sess_take_new_rule(s, text, sizeof(text)));
    CHECKF(!strncmp(text, "allow ", 6) && strstr(text, "a.txt"), "rule %s", text);
    CHECK(!sess_take_new_rule(s, text, sizeof(text)));
    push_call(&e, "toolu_w3", "write", "{\"path\":\"a.txt\",\"content\":\"three\"}", "done");
    CHECK(sess_send(s, "once more", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 3000));
    CHECK(lenv_read(&e, "a.txt", text, sizeof(text)) && !strcmp(text, "three"));

    // deny with a message
    push_call(&e, "toolu_w4", "write", "{\"path\":\"b.txt\",\"content\":\"nope\"}", "ok, not writing");
    CHECK(sess_send(s, "write b", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION));
    sess_answer_permission(s, PANS_DENY, "not now");
    CHECK(lwait_done(s));
    CHECK(!lenv_read(&e, "b.txt", text, sizeof(text)));
    const u32 n = lsrv_requests(e.srv);
    CHECK(lsrv_request(e.srv, n - 1, nullptr, &body));
    CHECK(lcontains(&body, "Denied by the user: not now"));
    lmsg_text(s, lmsg_count(s) - 2, &txt);
    CHECK(lcontains(&txt, "Denied by the user: not now"));
    sess_close(s);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_plan_mode, "loop: plan mode denies writes without asking") {
    LoopEnv e;
    CHECK(lenv_init(&e, "plan"));
    e.st.mode = PERM_PLAN;
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    push_call(&e, "toolu_p", "write", "{\"path\":\"c.txt\",\"content\":\"x\"}", "ok");
    CHECK(sess_send(s, "write c", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 3000));
    char text[64];
    CHECK(!lenv_read(&e, "c.txt", text, sizeof(text)));
    Vec<char> txt = {};
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "Permission denied"));
    sess_close(s);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_ask_user, "loop: ask_user question answered") {
    LoopEnv e;
    CHECK(lenv_init(&e, "ask"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    push_call(&e, "toolu_q", "ask_user", "{\"question\":\"Which color?\",\"options\":[\"red\",\"blue\"],\"multiple\":false}", "Blue it is.");
    CHECK(sess_send(s, "pick a color", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_QUESTION));
    sess_lock_read(s);
    const QuestionAsk* q = sess_question(s);
    CHECK(q && !strcmp(q->question, "Which color?") && q->option_count == 2 && !strcmp(q->options[1], "blue") && !q->multiple);
    sess_unlock_read(s);
    sess_answer_question(s, "blue");
    CHECK(lwait_done(s));
    Vec<char> body = {};
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECK(lcontains(&body, "The user answered: blue"));
    CHECK(lmsg_count(s) == 4);
    sess_close(s);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_loop_rewind, "loop: changed files, original, rewind restores") {
    LoopEnv e;
    CHECK(lenv_init(&e, "rewind"));
    e.st.mode = PERM_AUTO_EDIT;
    CHECK(lenv_write(&e, "f.txt", "orig"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    Vec<char> sse = {};
    sse_answer(&sse, "hi");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s, "hello", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    push_call(&e, "toolu_e", "write", "{\"path\":\"f.txt\",\"content\":\"changed\"}", "changed it");
    CHECK(sess_send(s, "change f", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    char text[64];
    CHECK(lenv_read(&e, "f.txt", text, sizeof(text)) && !strcmp(text, "changed"));
    Vec<char> files = {}, orig = {};
    CHECK(sess_changed_files(s, &files) == 1);
    CHECK(files.data && strstr(files.data, "f.txt"));
    bool existed = false;
    CHECK(files.data && sess_original(s, files.data, &orig, &existed) && existed);
    CHECK(orig.count == 4 && !memcmp(orig.data, "orig", 4));
    CHECK(lmsg_count(s) == 6);
    CHECK(sess_rewind(s, 2, nullptr));
    CHECK(lmsg_count(s) == 2);
    CHECK(lenv_read(&e, "f.txt", text, sizeof(text)) && !strcmp(text, "orig"));
    char id[SESSION_ID_CAP];
    strcpy_s(id, sizeof(id), sess_header(s)->id);
    sess_close(s);
    s = sess_open(LOOP_PROJECT, id);
    CHECK(s && lmsg_count(s) == 2);
    if (s) {
        Vec<char> none = {};
        CHECK(sess_changed_files(s, &none) == 0);
        vec_free(&none);
        sess_close(s);
    }
    vec_free(&sse);
    vec_free(&files);
    vec_free(&orig);
    lenv_free(&e);
}
