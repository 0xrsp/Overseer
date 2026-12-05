// Chat titles (agent/title.h): provisional titles, cleaning model answers, the title at send time and the AI title
// from a recorded stream.
#include "agent/replay.h"
#include "agent/title.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "test.h"
#include "test_loop.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static bool clean_is(const char* reply, const char* want) {
    char out[256];
    const bool ok = title_clean(reply, (u32)strlen(reply), out, sizeof(out));
    if (!want) return !ok;
    if (!ok || strcmp(out, want)) {
        if (g_verbose) printf("    title_clean(\"%s\") = \"%s\"\n", reply, ok ? out : "(false)");
        return false;
    }
    return true;
}

TEST(test_title_text, "title: provisional title and cleaning model answers") {
    char out[256];
    CHECK(title_from_prompt("Say hello\nplease", out, sizeof(out)) && !strcmp(out, "Say hello"));
    CHECK(title_from_prompt("\n\n  \t fix\tthe   bug  \r\nmore", out, sizeof(out)) && !strcmp(out, "fix the bug"));
    CHECK(!title_from_prompt(" \n\t\r\n", out, sizeof(out)) && !out[0]);
    CHECK(!title_from_prompt(nullptr, out, sizeof(out)));
    // Cut at TITLE_CHARS_MAX code points, never inside one.
    char longer[400] = "";
    for (u32 i = 0; i < 70; ++i) str_append(longer, sizeof(longer), "\xC3\xA9");     // é
    const u32 n = title_from_prompt(longer, out, sizeof(out));
    CHECKF(n == TITLE_CHARS_MAX * 2, "%u bytes", n);
    char tiny[6];
    CHECK(title_from_prompt("\xC3\xA9\xC3\xA9\xC3\xA9", tiny, sizeof(tiny)) == 4 && !strcmp(tiny, "\xC3\xA9\xC3\xA9"));

    CHECK(clean_is("Fix login redirect", "Fix login redirect"));
    CHECK(clean_is("\"Fix login redirect.\"\n", "Fix login redirect"));
    CHECK(clean_is("**Title:** `Sidebar flicker on resize`", "Sidebar flicker on resize"));
    CHECK(clean_is("title: Composer drafts", "Composer drafts"));
    CHECK(clean_is("\n\n# Plan the release\nSecond line", "Plan the release"));
    CHECK(clean_is("\xE2\x80\x9C" "Caf\xC3\xA9 menu app" "\xE2\x80\x9D", "Caf\xC3\xA9 menu app"));
    CHECK(clean_is("  \"\"  ", nullptr));
    CHECK(clean_is("", nullptr));
    CHECK(clean_is("Title:", nullptr));

    char msg[8192];
    title_user_message("hello", msg, sizeof(msg));
    CHECK(strstr(msg, "<message>\nhello\n</message>"));
    char big[6000];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    title_user_message(big, msg, sizeof(msg));
    CHECK(strstr(msg, "[...]") && strlen(msg) < 4200);
    CHECK(!strcmp(title_model(PROV_ANTHROPIC), "claude-haiku-5-5") && !title_model(PROV_COMPAT)[0]);
}

TEST(test_title_at_send, "title: set when the first prompt is sent, before any answer") {
    LoopEnv e;
    CHECK(lenv_init(&e, "title_send"));
    Vec<char> sse = {};
    sse_answer(&sse, "Sure.");
    lsrv_push(e.srv, 200, nullptr, sse.data, 0);        // held until released
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "  Fix the flaky\nlogin test", nullptr, 0, &e.ctx));
    sess_lock_read(s);
    CHECKF(!strcmp(sess_header(s)->title, "Fix the flaky"), "title \"%s\"", sess_header(s)->title);
    sess_unlock_read(s);
    lsrv_release(e.srv);
    CHECK(lwait_done(s));
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s, "Another prompt", nullptr, 0, &e.ctx));      // later prompts keep the title
    CHECK(lwait_done(s));
    sess_lock_read(s);
    CHECK(!strcmp(sess_header(s)->title, "Fix the flaky"));
    sess_unlock_read(s);
    CHECKF(lsrv_requests(e.srv) == 2, "%u requests", lsrv_requests(e.srv));     // ai_title off: no title request
    sess_close(s);
    vec_free(&sse);
    lenv_free(&e);
}

static bool write_file(const char* dir, const char* name, const Vec<char>* data) {
    char p[1200];
    snprintf(p, sizeof(p), "%s\\%s", dir, name);
    wchar_t w[1200];
    if (!wide_from_utf8_trunc(w, ARRAY_COUNT(w), p)) return false;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, data->data, data->count, &put, nullptr) && put == data->count;
    CloseHandle(h);
    return ok;
}

static bool make_dir(const char* path) {
    wchar_t w[1100];
    return wide_from_utf8_trunc(w, ARRAY_COUNT(w), path) && (CreateDirectoryW(w, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
}

static bool wait_title(AgentSession* s, const char* want, u32 ms) {
    const f64 end = timer_now() + ms / 1000.0;
    for (;;) {
        sess_lock_read(s);
        const bool got = !strcmp(sess_header(s)->title, want);
        sess_unlock_read(s);
        if (got) return true;
        if (timer_now() > end) return false;
        Sleep(10);
    }
}

TEST(test_title_ai, "title: a fast model's answer replaces the provisional title") {
    LoopEnv e;
    CHECK(lenv_init(&e, "title_ai", false));
    char dir[1024], sub[1100];
    snprintf(dir, sizeof(dir), "%s\\rec", e.dir);
    snprintf(sub, sizeof(sub), "%s\\title", dir);
    CHECK(make_dir(dir) && make_dir(sub));
    Vec<char> answer = {}, title = {};
    sse_answer(&answer, "Hi team!");
    sse_answer(&title, "**Title:** \"Greeting the team.\"");
    CHECK(write_file(dir, "1.sse", &answer) && write_file(sub, "1.sse", &title));
    snprintf(e.acct.base_url, sizeof(e.acct.base_url), "replay:%s", dir);
    acct_secret_delete(e.acct.id);
    e.ctx.account = e.acct;
    e.ctx.ai_title = true;
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "say hi to the team", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(wait_title(s, "Greeting the team", 5000));
    CHECK(lmsg_count(s) == 2);
    sess_close(s);

    // No recording for the title request (it fails): the provisional title stays.
    snprintf(sub, sizeof(sub), "%s\\rec2", e.dir);
    CHECK(make_dir(sub));
    CHECK(write_file(sub, "1.sse", &answer));
    snprintf(e.ctx.account.base_url, sizeof(e.ctx.account.base_url), "replay:%s", sub);
    s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "second chat", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    Sleep(50);
    sess_lock_read(s);
    CHECK(!strcmp(sess_header(s)->title, "second chat"));
    sess_unlock_read(s);
    sess_close(s);

    vec_free(&answer);
    vec_free(&title);
    lenv_free(&e);
}
