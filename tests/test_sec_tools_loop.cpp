// Security review, agent loop level: a read-only call through a junction out of the project asks (it used to run
// unasked in every mode), and auto-edit asks before writing git hooks.
#include "agent/fsutil.h"
#include "zc/str.h"
#include "test.h"
#include "test_loop.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static bool secl_junction(const char* link, const char* target) {
    wchar_t wl[PATH_CAP], wt[PATH_CAP], cmd[2 * PATH_CAP + 64];
    if (!wide_from_utf8_trunc(wl, PATH_CAP, link) || !wide_from_utf8_trunc(wt, PATH_CAP, target)) return false;
    _snwprintf_s(cmd, ARRAY_COUNT(cmd), _TRUNCATE, L"cmd.exe /d /c mklink /J \"%s\" \"%s\" >nul", wl, wt);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code == 0 && path_is_dir(link);
}

static void secl_call(LoopEnv* e, const char* id, const char* name, const char* args, const char* answer) {
    Vec<char> sse = {};
    sse_call(&sse, id, name, args);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    sse_answer(&sse, answer);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    vec_free(&sse);
}

// Runs one call that must stop at a permission prompt whose reason contains `why`; denies it.
static void secl_expect_ask(LoopEnv* e, AgentSession* s, const char* id, const char* name, const char* args, const char* why) {
    secl_call(e, id, name, args, "ok");
    CHECK(sess_send(s, "go", nullptr, 0, &e->ctx));
    const bool asked = lwait_state(s, SS_PERMISSION);
    CHECKF(asked, "%s %s ran without asking", name, args);
    if (asked) {
        sess_lock_read(s);
        const PermissionAsk* a = sess_permission(s);
        CHECKF(a && strstr(a->why, why), "why: %s", a ? a->why : "(none)");
        sess_unlock_read(s);
        sess_answer_permission(s, PANS_DENY, nullptr);
    }
    CHECK(lwait_done(s));
}

TEST(test_sec_loop_junction_asks, "sec: loop asks before a call follows a junction out of the project") {
    LoopEnv e;
    CHECK(lenv_init(&e, "secjunc"));
    char outside[PATH_CAP], link[PATH_CAP], p[PATH_CAP], err[256];
    snprintf(outside, PATH_CAP, "%s\\outside", e.dir);
    snprintf(p, PATH_CAP, "%s\\secret.txt", outside);
    CHECK(fs_write_atomic(p, "top secret", 10, err, sizeof(err)));
    snprintf(link, PATH_CAP, "%s\\lnk", e.root);
    if (!secl_junction(link, outside)) {
        printf("  (mklink /J failed: skipped)\n");
        lenv_free(&e);
        return;
    }
    e.st.mode = PERM_PLAN;      // read-only tools run unasked in plan mode, unless they leave the project
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    secl_expect_ask(&e, s, "toolu_r1", "read", "{\"path\":\"lnk/secret.txt\"}", "link");
    Vec<char> body = {};
    const u32 n = lsrv_requests(e.srv);
    CHECK(lsrv_request(e.srv, n - 1, nullptr, &body));
    CHECK(!lcontains(&body, "top secret"));
    sess_close(s);
    vec_free(&body);
    lenv_free(&e);
}

TEST(test_sec_loop_protected_asks, "sec: auto-edit asks before writing .git hooks") {
    LoopEnv e;
    CHECK(lenv_init(&e, "secgit"));
    e.st.mode = PERM_AUTO_EDIT;
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    secl_expect_ask(&e, s, "toolu_g1", "write", "{\"path\":\".git/hooks/pre-commit\",\"content\":\"calc\"}", ".git");
    char text[64];
    CHECK(!lenv_read(&e, ".git/hooks/pre-commit", text, sizeof(text)));
    sess_close(s);
    lenv_free(&e);
}
