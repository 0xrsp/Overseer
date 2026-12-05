// Agent loop: skill folders are extra read-only roots (read without a prompt; writes there still ask).
#include "test_loop.h"
#include "zc/str.h"
#include "project/skills.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static bool make_dir(const char* p) {
    wchar_t w[1100];
    return wide_from_utf8_trunc(w, ARRAY_COUNT(w), p) && (CreateDirectoryW(w, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
}

static bool put_file(const char* p, const char* text) {
    wchar_t w[1100];
    if (!wide_from_utf8_trunc(w, ARRAY_COUNT(w), p)) return false;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, text, (DWORD)strlen(text), &put, nullptr) && put == strlen(text);
    CloseHandle(h);
    return ok;
}

static void json_path(const char* p, char* out, u32 cap) {      // backslashes doubled for a JSON string
    u32 n = 0;
    for (; *p && n + 3 < cap; ++p) {
        if (*p == '\\') out[n++] = '\\';
        out[n++] = *p;
    }
    out[n] = 0;
}

TEST(test_loop_skill_roots, "loop: read-only tools read skill folders without asking; writes there ask") {
    LoopEnv e;
    CHECK(lenv_init(&e, "skillroots"));
    char user[1100], skill[1100], md[1200], ref[1200], other[1200];
    snprintf(user, sizeof(user), "%s\\userskills", e.dir);
    snprintf(skill, sizeof(skill), "%s\\demo-skill", user);
    snprintf(md, sizeof(md), "%s\\SKILL.md", skill);
    snprintf(ref, sizeof(ref), "%s\\reference.txt", skill);
    snprintf(other, sizeof(other), "%s\\outside.txt", e.dir);
    CHECK(make_dir(user) && make_dir(skill));
    CHECK(put_file(md, "---\nname: demo-skill\ndescription: A demo skill for the test\n---\nUse reference.txt.\n"));
    CHECK(put_file(ref, "skill-reference-content-7\n"));
    CHECK(put_file(other, "outside-content\n"));
    const SkillSources src = { "", user, "" };
    skills_set_sources(&src);

    char jref[2400], jother[2400], jskill[2400], args[2600];
    json_path(ref, jref, sizeof(jref));
    json_path(other, jother, sizeof(jother));
    json_path(skill, jskill, sizeof(jskill));
    Vec<char> sse = {}, body = {};
    // 1. read + grep inside the skill folder: no prompt (Ask mode).
    sse.count = 0;
    sse_begin(&sse);
    snprintf(args, sizeof(args), "{\"path\":\"%s\"}", jref);
    sse_tool(&sse, 0, "toolu_r", "read", args);
    snprintf(args, sizeof(args), "{\"pattern\":\"reference-content\",\"path\":\"%s\"}", jskill);
    sse_tool(&sse, 1, "toolu_g", "grep", args);
    sse_end(&sse, "tool_use");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "read it");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "use the skill", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE);
    CHECK(lsrv_request(e.srv, 1, nullptr, &body));
    CHECKF(lcontains(&body, "skill-reference-content-7"), "%s", body.data ? body.data : "");
    CHECK(!lcontains(&body, "outside the project folders"));

    // 2. a read outside both the project and the skills still asks; a write into the skill folder asks too.
    snprintf(args, sizeof(args), "{\"path\":\"%s\"}", jother);
    sse_call(&sse, "toolu_o", "read", args);
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "ok");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s, "read outside", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION, 5000));
    sess_answer_permission(s, PANS_DENY, nullptr);
    CHECK(lwait_done(s));
    e.st.mode = PERM_AUTO_EDIT;
    sess_set_settings(s, &e.st);
    snprintf(args, sizeof(args), "{\"path\":\"%s\",\"content\":\"changed\"}", jref);
    sse_call(&sse, "toolu_w", "write", args);
    lsrv_push(e.srv, 200, nullptr, sse.data);
    sse_answer(&sse, "ok");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s, "write in the skill", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION, 5000));
    sess_lock_read(s);
    CHECK(sess_permission(s) && strstr(sess_permission(s)->why, "outside the project"));
    sess_unlock_read(s);
    sess_answer_permission(s, PANS_DENY, nullptr);
    CHECK(lwait_done(s));
    char text[64];
    wchar_t w[1200];
    wide_from_utf8_trunc(w, ARRAY_COUNT(w), ref);
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD got = 0;
    CHECK(h != INVALID_HANDLE_VALUE && ReadFile(h, text, sizeof(text) - 1, &got, nullptr));
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    text[got] = 0;
    CHECK(!strcmp(text, "skill-reference-content-7\n"));
    sess_close(s);
    vec_free(&sse);
    vec_free(&body);
    lenv_free(&e);
}
