// Agent loop: replay transport (per account and forced) and the provider switch notice.
#include "test_loop.h"
#include "agent/replay.h"
#include "zc/str.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool make_replay_dir(const LoopEnv* e, const char* name, char* out, u32 cap) {
    snprintf(out, cap, "%s\\%s", e->dir, name);
    wchar_t w[1100];
    return wide_from_utf8_trunc(w, ARRAY_COUNT(w), out) && (CreateDirectoryW(w, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
}

static bool write_file(const char* dir, const char* name, const char* text, u32 len) {
    char p[1200];
    snprintf(p, sizeof(p), "%s\\%s", dir, name);
    wchar_t w[1200];
    if (!wide_from_utf8_trunc(w, ARRAY_COUNT(w), p)) return false;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, text, len, &put, nullptr) && put == len;
    CloseHandle(h);
    return ok;
}

TEST(test_loop_replay, "loop: replay transport (recorded read call + final answer)") {
    LoopEnv e;
    CHECK(lenv_init(&e, "replay", false));
    char dir[1024];
    test_data_path("loop/replay", dir, sizeof(dir));
    snprintf(e.acct.base_url, sizeof(e.acct.base_url), "replay:%s", dir);
    acct_secret_delete(e.acct.id);          // replay needs no key
    e.ctx.account = e.acct;
    CHECK(lenv_write(&e, "README.md", "# Demo\n\nA small command-line tool.\n"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "Give me an overview", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 5000));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 4, "%u messages", lmsg_count(s));
    Vec<char> txt = {};
    lmsg_text(s, 1, &txt);
    CHECK(lcontains(&txt, "README.md") && lcontains(&txt, "best place to start"));
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "A small command-line tool."));
    lmsg_text(s, 3, &txt);
    CHECK(lcontains(&txt, "## Overview"));
    sess_close(s);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_replay_forced, "loop: agent_set_replay_dir forces replay, falls back to the last file") {
    LoopEnv e;
    CHECK(lenv_init(&e, "forced", false));
    char dir[1024];
    CHECK(make_replay_dir(&e, "rec", dir, sizeof(dir)));
    Vec<char> sse = {}, txt = {};
    sse_answer(&sse, "forced answer");
    CHECK(write_file(dir, "1.sse", sse.data, sse.count));
    agent_set_replay_dir(dir);
    e.ctx.account.provider = PROV_OPENAI;   // the recording's format picks the adapter
    str_copy(e.ctx.account.base_url, sizeof(e.ctx.account.base_url), "https://example.invalid");
    acct_secret_delete(e.acct.id);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "one", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    CHECK(sess_send(s, "two", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    agent_set_replay_dir(nullptr);
    CHECK(lstate(s) == SS_IDLE && lmsg_count(s) == 4);
    lmsg_text(s, 3, &txt);
    CHECK(lcontains(&txt, "forced answer"));
    sess_close(s);
    vec_free(&sse);
    vec_free(&txt);
    lenv_free(&e);
}

TEST(test_loop_switch, "loop: switching provider adds a notice") {
    LoopEnv e;
    CHECK(lenv_init(&e, "switch", false));
    char a_dir[1024], o_dir[1024], src[1024];
    CHECK(make_replay_dir(&e, "anthropic", a_dir, sizeof(a_dir)) && make_replay_dir(&e, "openai", o_dir, sizeof(o_dir)));
    Vec<char> sse = {};
    sse_answer(&sse, "from claude");
    CHECK(write_file(a_dir, "1.sse", sse.data, sse.count));
    u32 len = 0;
    char* rec = test_read_file(test_data_path("openai/text_reasoning.sse", src, sizeof(src)), &len);
    CHECK(rec && write_file(o_dir, "1.sse", rec, len));
    free(rec);
    snprintf(e.ctx.account.base_url, sizeof(e.ctx.account.base_url), "replay:%s", a_dir);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "hi claude", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));

    TurnContext ctx2 = e.ctx;
    ctx2.account.id = e.acct.id + 1000;
    ctx2.account.provider = PROV_OPENAI;
    str_copy(ctx2.account.model, sizeof(ctx2.account.model), "gpt-6.2");
    snprintf(ctx2.account.base_url, sizeof(ctx2.account.base_url), "replay:%s", o_dir);
    SessionSettings st = e.st;
    st.account = ctx2.account.id;
    str_copy(st.model, sizeof(st.model), "gpt-6.2");
    sess_set_settings(s, &st);
    CHECK(sess_send(s, "hi gpt", nullptr, 0, &ctx2));
    CHECK(lwait_done(s));
    CHECK(lstate(s) == SS_IDLE);
    CHECKF(lmsg_count(s) == 5, "%u messages", lmsg_count(s));
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    if (t->msgs.count == 5) {
        const Part* p = tr_part(t, 2, 0);
        CHECK(p->kind == PART_NOTICE && strstr(tr_s(t, p->text), "Switched to") && strstr(tr_s(t, p->text), "OpenAI"));
        CHECK(t->msgs.data[4].role == ROLE_ASSISTANT && t->msgs.data[4].provider == PROV_OPENAI);
    }
    sess_unlock_read(s);
    CHECK(!strcmp(sess_header(s)->model, "gpt-6.2"));
    sess_close(s);
    vec_free(&sse);
    lenv_free(&e);
}
