// Background shells in the agent loop: a job that exits wakes an idle agent with a report, a job that exits
// mid-turn is reported after the next tool results (no extra turn), a job the user stops is reported at the next
// turn without starting one. Commands run under the cmd.exe fallback (no Git Bash needed).
#include "test_loop.h"
#include "zc/json.h"
#include "test.h"
#include <windows.h>
#include <string.h>

namespace {
constexpr const char* REPORT = "update from the app";       // the report's header (tool descriptions don't say it)

u32 count_of(const Vec<char>* v, const char* needle) {
    u32 n = 0;
    for (const char* p = v->data; p && (p = strstr(p, needle)); p += strlen(needle)) ++n;
    return n;
}

bool wait_requests(LoopEnv* e, u32 n, u32 ms) {
    for (u32 t = 0; t < ms; t += 10) {
        if (lsrv_requests(e->srv) >= n) return true;
        Sleep(10);
    }
    return false;
}

// The first job's info once it has ended (polls).
bool wait_ended(AgentSession* s, BgJobInfo* info, u32 ms) {
    for (u32 t = 0; t < ms; t += 10) {
        if (sess_bg_list(s, info, 1, nullptr) == 1 && info->state != BGJ_RUNNING) return true;
        Sleep(10);
    }
    return false;
}

bool has_app_note(AgentSession* s) {
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    bool found = false;
    for (u32 i = 0; i < t->parts.count && !found; ++i) found = t->parts.data[i].kind == PART_TEXT && (t->parts.data[i].flags & PF_APP_NOTE);
    sess_unlock_read(s);
    return found;
}

AgentSession* start(LoopEnv* e) {
    SessionSettings st = e->st;
    st.mode = PERM_FULL;
    return sess_create(LOOP_PROJECT, &st);
}
}  // namespace

TEST(test_loop_bg_idle_notify, "loop: a background shell that exits wakes the idle agent with a report") {
    LoopEnv e;
    CHECK(lenv_init(&e, "bgidle"));
    Vec<char> sse = {}, body = {};
    sse_call(&sse, "toolu_bg", "shell",
             R"({"command":"ping -n 2 127.0.0.1 >nul & echo bg-done-marker","run_in_background":true,"description":"wait then print"})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Started it.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "It finished.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = start(&e);
    CHECK(sess_send(s, "Run it in the background", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECKF(lsrv_requests(e.srv) == 2, "%u requests", lsrv_requests(e.srv));
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECK(lcontains(&body, "Started background shell 1") && !lcontains(&body, REPORT));
    // The job ends ~1 s later: a turn of its own tells the agent.
    CHECK(wait_requests(&e, 3, 15000));
    CHECK(lwait_done(s));
    CHECK(lsrv_request(e.srv, 2, nullptr, &body));
    CHECK(count_of(&body, REPORT) == 1);
    CHECK(lcontains(&body, "exited with code 0") && lcontains(&body, "bg-done-marker"));
    CHECK(has_app_note(s));
    BgJobInfo info;
    CHECK(sess_bg_list(s, &info, 1, nullptr) == 1);
    CHECK(info.state == BGJ_EXITED && info.exit_code == 0 && !strcmp(info.description, "wait then print"));
    Vec<char> cmd = {}, cwd = {}, out = {};
    CHECK(sess_bg_detail(s, info.id, &info, &cmd, &cwd, &out));
    CHECK(lcontains(&cmd, "echo bg-done-marker") && lcontains(&out, "bg-done-marker") && !strcmp(cwd.data, e.root));
    Sleep(300);
    CHECK(lsrv_requests(e.srv) == 3);       // told once
    sess_close(s);
    vec_free(&cmd);
    vec_free(&cwd);
    vec_free(&out);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_loop_bg_midturn, "loop: a background shell that exits mid-turn is reported after the tool results") {
    LoopEnv e;
    CHECK(lenv_init(&e, "bgmid"));
    Vec<char> sse = {}, body = {};
    sse_call(&sse, "toolu_bg", "shell", R"({"command":"echo quick-marker","run_in_background":true})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_call(&sse, "toolu_fg", "shell", R"({"command":"ping -n 2 127.0.0.1 >nul"})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Done.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = start(&e);
    CHECK(sess_send(s, "Go", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 15000));
    Sleep(500);
    CHECKF(lsrv_requests(e.srv) == 3, "%u requests", lsrv_requests(e.srv));      // no turn of its own
    CHECK(lsrv_request(e.srv, 2, nullptr, &body));
    CHECK(count_of(&body, REPORT) == 1 && lcontains(&body, "quick-marker"));
    CHECK(has_app_note(s));
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_loop_bg_user_stop, "loop: a background shell the user stops is reported at the next turn") {
    LoopEnv e;
    CHECK(lenv_init(&e, "bgstop"));
    Vec<char> sse = {}, body = {};
    sse_call(&sse, "toolu_bg", "shell", R"({"command":"ping -n 30 127.0.0.1 >nul","run_in_background":true})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Running.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Noted.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = start(&e);
    CHECK(sess_send(s, "Start the server", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    BgJobInfo info;
    CHECK(sess_bg_list(s, &info, 1, nullptr) == 1 && info.state == BGJ_RUNNING);
    CHECK(sess_bg_stop(s, info.id));
    CHECK(wait_ended(s, &info, 10000));
    CHECK(info.state == BGJ_KILLED && info.by_user);
    Sleep(300);
    CHECKF(lsrv_requests(e.srv) == 2, "%u requests", lsrv_requests(e.srv));      // no turn for a stop
    CHECK(sess_send(s, "What happened?", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(lsrv_request(e.srv, 2, nullptr, &body));
    CHECK(count_of(&body, REPORT) == 1 && lcontains(&body, "stopped by the user"));
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_loop_bg_stop_all, "loop: stopping all background shells (archiving a chat) ends every running one") {
    LoopEnv e;
    CHECK(lenv_init(&e, "bgstopall"));
    Vec<char> sse = {};
    sse_call(&sse, "toolu_bg", "shell", R"({"command":"ping -n 30 127.0.0.1 >nul","run_in_background":true})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_call(&sse, "toolu_bg2", "shell", R"({"command":"ping -n 30 127.0.0.1 >nul","run_in_background":true})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Both running.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = start(&e);
    CHECK(sess_send(s, "Start two", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECKF(sess_bg_running(s) == 2, "%u running", sess_bg_running(s));
    CHECK(sess_bg_stop_all(s) == 2);
    const DWORD t0 = GetTickCount();
    while (sess_bg_running(s) && GetTickCount() - t0 < 10000) Sleep(20);
    CHECK(sess_bg_running(s) == 0);
    CHECK(sess_bg_stop_all(s) == 0);
    sess_close(s);
    vec_free(&sse);
    lenv_free(&e);
}

TEST(test_loop_bg_close_running,"loop: closing a session ends its running background shells") {
    LoopEnv e;
    CHECK(lenv_init(&e, "bgclose"));
    Vec<char> sse = {};
    sse_call(&sse, "toolu_bg", "shell", R"({"command":"ping -n 30 127.0.0.1 >nul","run_in_background":true})");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "Running.");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = start(&e);
    CHECK(sess_send(s, "Start it", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    BgJobInfo info;
    CHECK(sess_bg_list(s, &info, 1, nullptr) == 1 && info.state == BGJ_RUNNING);
    const DWORD t0 = GetTickCount();
    sess_close(s);
    CHECK(GetTickCount() - t0 < 10000);
    CHECK(lsrv_requests(e.srv) == 2);
    vec_free(&sse);
    lenv_free(&e);
}
