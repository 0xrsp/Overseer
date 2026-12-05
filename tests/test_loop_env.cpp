// Shared setup for the agent loop tests (test_loop.h).
#include "test_loop.h"
#include "core/json.h"
#include "zc/str.h"
#include "project/paths.h"
#include "project/skills.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static u32 s_next_account = 9100;

static bool make_dir(const char* path8) {
    wchar_t w[1100];
    return wide_from_utf8_trunc(w, ARRAY_COUNT(w), path8) && (CreateDirectoryW(w, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS);
}

bool lenv_init(LoopEnv* e, const char* name, bool server) {
    *e = {};
    char sub[128];
    snprintf(sub, sizeof(sub), "loop-%s", name);
    test_temp_path8(sub, e->dir, sizeof(e->dir));
    char data[1100];
    snprintf(data, sizeof(data), "%s\\data", e->dir);
    snprintf(e->root, sizeof(e->root), "%s\\proj", e->dir);
    if (!make_dir(e->dir) || !make_dir(data) || !make_dir(e->root)) return false;
    paths_init(data, nullptr, true);
    acct_set_cred_prefix(test_cred_prefix());
    static const SkillSources no_skills = { "", "", "" };
    skills_set_sources(&no_skills);
    if (server) {
        e->srv = lsrv_start();
        if (!e->srv) return false;
    }
    Account* a = &e->acct;
    a->id = s_next_account++;
    a->provider = PROV_ANTHROPIC;
    a->kind = ACCT_API_KEY;
    a->effort = EFF_DEFAULT;
    str_copy(a->label, sizeof(a->label), "loop test");
    if (server) snprintf(a->base_url, sizeof(a->base_url), "http://127.0.0.1:%u", lsrv_port(e->srv));
    str_copy(a->model, sizeof(a->model), LOOP_MODEL);
    const char* key = "sk-ant-loop-test";
    if (!acct_secret_set(a->id, key, (u32)strlen(key))) return false;
    e->ctx.account = *a;
    e->ctx.root = e->root;
    e->ctx.global_instructions = "";
    e->ctx.project_instructions = "";
    e->st.account = a->id;
    str_copy(e->st.model, sizeof(e->st.model), LOOP_MODEL);
    e->st.effort = EFF_DEFAULT;
    e->st.mode = PERM_ASK;
    return true;
}

void lenv_free(LoopEnv* e) {
    skills_set_sources(nullptr);
    acct_secret_delete(e->acct.id);
    lsrv_stop(e->srv);
    e->srv = nullptr;
}

static bool full_path(const LoopEnv* e, const char* rel, wchar_t* w, u32 cap) {
    char p[1200];
    snprintf(p, sizeof(p), "%s\\%s", e->root, rel);
    return wide_from_utf8_trunc(w, cap, p) > 0;
}

bool lenv_write(const LoopEnv* e, const char* rel, const char* text) {
    wchar_t w[1200];
    if (!full_path(e, rel, w, ARRAY_COUNT(w))) return false;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, text, (DWORD)strlen(text), &put, nullptr) && put == strlen(text);
    CloseHandle(h);
    return ok;
}

bool lenv_read(const LoopEnv* e, const char* rel, char* out, u32 cap) {
    wchar_t w[1200];
    out[0] = 0;
    if (!full_path(e, rel, w, ARRAY_COUNT(w))) return false;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    const bool ok = ReadFile(h, out, cap - 1, &got, nullptr);
    out[ok ? got : 0] = 0;
    CloseHandle(h);
    return ok;
}

// ---- SSE builders ----

static void event(Vec<char>* o, const char* type, const char* json) { buf_printf(o, "event: %s\ndata: %s\n\n", type, json); }

void sse_begin_usage(Vec<char>* o, u64 input_tokens) {
    buf_printf(o,
               "event: message_start\ndata: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_test\",\"type\":\"message\","
               "\"role\":\"assistant\",\"model\":\"claude-opus-5-5\",\"content\":[],\"stop_reason\":null,\"usage\":{\"input_tokens\":%llu,"
               "\"output_tokens\":1}}}\n\n",
               (unsigned long long)input_tokens);
}

void sse_begin(Vec<char>* o) { sse_begin_usage(o, 100); }

void sse_answer_usage(Vec<char>* o, const char* text, u64 input_tokens) {
    o->count = 0;
    sse_begin_usage(o, input_tokens);
    sse_text(o, 0, text);
    sse_end(o, "end_turn");
}

void sse_call_usage(Vec<char>* o, const char* id, const char* name, const char* args_json, u64 input_tokens) {
    o->count = 0;
    sse_begin_usage(o, input_tokens);
    sse_tool(o, 0, id, name, args_json);
    sse_end(o, "tool_use");
}

void sse_text(Vec<char>* o, u32 index, const char* text) {
    buf_printf(o, "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":%u,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n", index);
    buf_printf(o, "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":%u,\"delta\":{\"type\":\"text_delta\",\"text\":\"", index);
    json_escape(o, text, (u32)strlen(text));
    buf_printf(o, "\"}}\n\nevent: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":%u}\n\n", index);
}

void sse_tool(Vec<char>* o, u32 index, const char* id, const char* name, const char* args_json) {
    buf_printf(o, "event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":%u,\"content_block\":{\"type\":\"tool_use\",\"id\":\"%s\",\"name\":\"%s\",\"input\":{}}}\n\n",
               index, id, name);
    buf_printf(o, "event: content_block_delta\ndata: {\"type\":\"content_block_delta\",\"index\":%u,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"", index);
    json_escape(o, args_json, (u32)strlen(args_json));
    buf_printf(o, "\"}}\n\nevent: content_block_stop\ndata: {\"type\":\"content_block_stop\",\"index\":%u}\n\n", index);
}

void sse_end(Vec<char>* o, const char* stop_reason) {
    buf_printf(o, "event: message_delta\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"%s\",\"stop_sequence\":null},\"usage\":{\"output_tokens\":20}}\n\n", stop_reason);
    event(o, "message_stop", "{\"type\":\"message_stop\"}");
}

void sse_answer(Vec<char>* o, const char* text) {
    o->count = 0;
    sse_begin(o);
    sse_text(o, 0, text);
    sse_end(o, "end_turn");
}

void sse_call(Vec<char>* o, const char* id, const char* name, const char* args_json) {
    o->count = 0;
    sse_begin(o);
    sse_tool(o, 0, id, name, args_json);
    sse_end(o, "tool_use");
}

// ---- waiting / reading ----

u8 lstate(AgentSession* s) {
    sess_lock_read(s);
    const u8 st = sess_status(s)->state;
    sess_unlock_read(s);
    return st;
}

bool lwait_state(AgentSession* s, u8 state, u32 ms) {
    for (u32 t = 0; t < ms; t += 5) {
        if (lstate(s) == state) return true;
        Sleep(5);
    }
    return false;
}

bool lwait_done(AgentSession* s, u32 ms) {
    for (u32 t = 0; t < ms; t += 5) {
        sess_lock_read(s);
        const u8 st = sess_status(s)->state;
        const bool live = sess_live(s) != nullptr;
        sess_unlock_read(s);
        if ((st == SS_IDLE || st == SS_ERROR) && !live) return true;
        Sleep(5);
    }
    return false;
}

u32 lmsg_count(AgentSession* s) {
    sess_lock_read(s);
    const u32 n = sess_transcript(s)->msgs.count;
    sess_unlock_read(s);
    return n;
}

void lmsg_text(AgentSession* s, u32 m, Vec<char>* out) {
    out->count = 0;
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    if (m < t->msgs.count) {
        for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            buf_printf(out, "[%u]", p->kind);
            const u32 fields[] = { p->text, p->id, p->name, p->args };
            for (u32 f : fields) {
                const char* s8 = tr_s(t, f);
                buf_append(out, s8, (u32)strlen(s8));
                buf_append(out, "|", 1);
            }
            buf_append(out, "\n", 1);
        }
    }
    sess_unlock_read(s);
    if (!out->data) buf_append(out, "", 0);
}

bool lcontains(const Vec<char>* v, const char* needle) { return v->data && strstr(v->data, needle) != nullptr; }
