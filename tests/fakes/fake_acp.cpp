// ade-fake-acp: scripted ACP v1 agent over stdio for the tests (never shipped). `--version N` answers initialize
// with protocol version N; `--no-sysprompt` / `--no-load` leave the systemPrompt / loadSession capabilities out;
// `--auth` makes session/new fail with "Authentication required" (-32000). The prompt's last text block picks the
// scenario:
//   info2                      one message: session id, sessions so far, systemPrompt mode / text, _meta append,
//                              prompt block count, the first block's start, CLAUDE_CONFIG_DIR / CODEX_HOME, CODEX_CONFIG
//   hello                      thought chunk, two message chunks, end_turn
//   files <read> <write>       tool_call → request_permission → fs/read_text_file (line 2, limit 1) →
//                              fs/write_text_file → tool_call_update (completed) → message "read=..|write=.." → end_turn
//   grep[<ms>]                 tool_call → tool_call_update in_progress with output → (pause ms) → completed with
//                              the full output → message "Found 2 TODOs." → end_turn
//   permwait                   tool_call + request_permission; cancelled outcome → stopReason cancelled
//   perm2                      two tool_call + request_permission rounds ("First", "Second") → message
//                              "first=<optionId> mode=<mode after the first answer> second=<optionId>" → end_turn
//   wait                       one chunk, then waits for session/cancel (10 s) → cancelled
//   extras                     plan, commands, usage, session info, config / mode updates, an unknown kind → end_turn
//   background <command line>  starts the program and leaves it running (a command put in the background) → end_turn
//   crash                      exits with code 5
//   prcreate                   tool_call running `gh pr create`, its output a pull request URL → end_turn
//   [CI update ...             (a CI report from the app) message "ci-heard: <its summary line>" → end_turn
#include "zc/json.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

CRITICAL_SECTION g_out, g_state;
u32 g_version = 1;
u32 g_sessions;
volatile LONG g_cancel;             // session/cancel seen for the running prompt
char g_new_info[1024];              // what session/new received (reported by "hello")
char g_sys_mode[32], g_sys_text[400], g_meta_append[400];   // reported by "info2"
bool g_no_sysprompt, g_no_load, g_auth;

struct Waiting {
    bool used;
    u64 id;
    HANDLE ev;
    JsonDoc doc;                    // the response
};
Waiting g_wait[16];
u64 g_next_id = 100;

void app(Vec<char>* v, const char* s) { buf_append(v, s, (u32)strlen(s)); }

void out_line(Vec<char>* m) {
    EnterCriticalSection(&g_out);
    buf_append(m, "\n", 1);
    DWORD put = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), m->data, m->count, &put, nullptr);
    LeaveCriticalSection(&g_out);
    vec_free(m);
}

void respond_raw(const char* raw_id, const char* result) {
    Vec<char> m = {};
    buf_printf(&m, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}", raw_id, result);
    out_line(&m);
}

void respond_error(const char* raw_id, int code, const char* msg) {
    Vec<char> m = {};
    buf_printf(&m, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%d,\"message\":\"%s\"}}", raw_id, code, msg);
    out_line(&m);
}

// session/update with `update_json` (an object body without braces).
void update(const char* sid, const char* update_json) {
    Vec<char> m = {};
    buf_printf(&m, "{\"jsonrpc\":\"2.0\",\"method\":\"session/update\",\"params\":{\"sessionId\":\"%s\",\"update\":{%s}}}", sid, update_json);
    out_line(&m);
}

void chunk(const char* sid, const char* kind, const char* msg_id, const char* text) {
    Vec<char> u = {};
    JsonWriter w;
    jw_init(&w, &u);
    jw_str(&w, "sessionUpdate");
    app(&u, ":");
    jw_str(&w, kind);
    if (msg_id) {
        app(&u, ",\"messageId\":");
        jw_str(&w, msg_id);
    }
    app(&u, ",\"content\":{\"type\":\"text\",\"text\":");
    jw_str(&w, text);
    app(&u, "}");
    update(sid, u.data);
    vec_free(&u);
}

// Sends a request to the client and waits for its response (null on timeout). The caller frees the doc.
JsonDoc* request(const char* method, const char* params_json, u32 timeout = 10000) {
    Waiting* slot = nullptr;
    EnterCriticalSection(&g_state);
    for (u32 i = 0; i < 16 && !slot; ++i)
        if (!g_wait[i].used) slot = &g_wait[i];
    const u64 id = ++g_next_id;
    if (slot) {
        slot->used = true;
        slot->id = id;
        slot->ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        slot->doc = {};
    }
    LeaveCriticalSection(&g_state);
    if (!slot) return nullptr;
    Vec<char> m = {};
    buf_printf(&m, "{\"jsonrpc\":\"2.0\",\"id\":%llu,\"method\":\"%s\",\"params\":%s}", (unsigned long long)id, method, params_json);
    out_line(&m);
    const bool got = WaitForSingleObject(slot->ev, timeout) == WAIT_OBJECT_0;
    JsonDoc* d = nullptr;
    EnterCriticalSection(&g_state);
    if (got) {
        d = (JsonDoc*)malloc(sizeof(JsonDoc));
        *d = slot->doc;
    } else {
        json_free(&slot->doc);
    }
    CloseHandle(slot->ev);
    slot->used = false;
    LeaveCriticalSection(&g_state);
    return d;
}

void free_doc(JsonDoc* d) {
    if (d) json_free(d);
    free(d);
}

const char* CONFIG_JSON =
    R"([{"id":"mode","name":"Mode","category":"mode","type":"select","currentValue":"%s","options":[{"value":"ask","name":"Ask"},{"value":"code","name":"Code"}]},)"
    R"({"id":"model","name":"Model","category":"model","type":"select","currentValue":"%s","options":[{"group":"fast","name":"Fast","options":[{"value":"m1","name":"Model 1"}]},{"group":"big","name":"Big","options":[{"value":"m2","name":"Model 2"}]}]},)"
    R"({"id":"fast","name":"Fast mode","category":"speed","type":"boolean","currentValue":%s},)"
    R"({"id":"weird","name":"Unknown type","type":"slider","currentValue":3}])";

char g_mode[32] = "ask", g_model[32] = "m1";
bool g_fast;

void config_json(Vec<char>* out) {
    buf_printf(out, CONFIG_JSON, g_mode, g_model, g_fast ? "true" : "false");
}

struct Prompt {
    char raw_id[80];
    char sid[64];
    char text[2048];            // the last text block
    char first[256];            // the first block's text (start)
    u32 blocks;
};

void escape(Vec<char>* out, const char* s) {
    JsonWriter w;
    jw_init(&w, out);
    jw_str(&w, s);
}

void scenario_files(const Prompt* p, char* stop) {
    char rd[1024] = "", wr[1024] = "";
    sscanf_s(p->text + 6, "%1023s %1023s", rd, (unsigned)sizeof(rd), wr, (unsigned)sizeof(wr));
    Vec<char> u = {};
    app(&u, "\"sessionUpdate\":\"tool_call\",\"toolCallId\":\"call-1\",\"title\":\"Read and write\",\"name\":\"rw\",\"kind\":\"edit\","
                   "\"status\":\"pending\",\"rawInput\":{\"read\":");
    escape(&u, rd);
    app(&u, "},\"locations\":[{\"path\":");
    escape(&u, rd);
    app(&u, ",\"line\":2}]");
    update(p->sid, u.data);
    vec_free(&u);
    Vec<char> perm = {};
    buf_printf(&perm, "{\"sessionId\":\"%s\",\"toolCall\":{\"toolCallId\":\"call-1\",\"title\":\"Read and write\"},\"options\":["
                      "{\"optionId\":\"allow\",\"name\":\"Allow once\",\"kind\":\"allow_once\"},"
                      "{\"optionId\":\"always\",\"name\":\"Always\",\"kind\":\"allow_always\"},"
                      "{\"optionId\":\"reject\",\"name\":\"Reject\",\"kind\":\"reject_once\"}]}", p->sid);
    JsonDoc* r = request("session/request_permission", perm.data);
    vec_free(&perm);
    const u32 outcome = r ? json_get(r, json_get(r, 0, "result"), "outcome") : JSON_NONE;
    const char* kind = r ? json_str(r, json_get(r, outcome, "outcome")) : "";
    const char* opt = r ? json_str(r, json_get(r, outcome, "optionId")) : "";
    if (!strcmp(kind, "cancelled")) {
        free_doc(r);
        strcpy_s(stop, 32, "cancelled");
        return;
    }
    if (strcmp(kind, "selected") || !strcmp(opt, "reject")) {
        free_doc(r);
        chunk(p->sid, "agent_message_chunk", "m2", "denied");
        return;
    }
    free_doc(r);
    update(p->sid, "\"sessionUpdate\":\"tool_call_update\",\"toolCallId\":\"call-1\",\"status\":\"in_progress\"");
    Vec<char> q = {};
    buf_printf(&q, "{\"sessionId\":\"%s\",\"path\":", p->sid);
    escape(&q, rd);
    app(&q, ",\"line\":2,\"limit\":1}");
    JsonDoc* rr = request("fs/read_text_file", q.data);
    vec_free(&q);
    char read_text[512] = "", write_text[512] = "";
    if (rr && json_get(rr, 0, "result") != JSON_NONE) strncpy_s(read_text, json_str(rr, json_get(rr, json_get(rr, 0, "result"), "content")), _TRUNCATE);
    else if (rr) snprintf(read_text, sizeof(read_text), "error %s", json_str(rr, json_get(rr, json_get(rr, 0, "error"), "message")));
    free_doc(rr);
    buf_printf(&q, "{\"sessionId\":\"%s\",\"path\":", p->sid);
    escape(&q, wr);
    app(&q, ",\"content\":\"written by fake\\nline 2\\n\"}");
    JsonDoc* wrr = request("fs/write_text_file", q.data);
    vec_free(&q);
    if (wrr && json_get(wrr, 0, "result") != JSON_NONE) strcpy_s(write_text, "ok");
    else if (wrr) snprintf(write_text, sizeof(write_text), "error %s", json_str(wrr, json_get(wrr, json_get(wrr, 0, "error"), "message")));
    free_doc(wrr);
    Vec<char> done = {};
    app(&done, "\"sessionUpdate\":\"tool_call_update\",\"toolCallId\":\"call-1\",\"status\":\"completed\",\"content\":["
                      "{\"type\":\"content\",\"content\":{\"type\":\"text\",\"text\":");
    escape(&done, read_text);
    app(&done, "}},{\"type\":\"diff\",\"path\":");
    escape(&done, wr);
    app(&done, ",\"oldText\":null,\"newText\":\"written by fake\\nline 2\\n\"}],\"rawOutput\":{\"ok\":true}");
    update(p->sid, done.data);
    vec_free(&done);
    char msg[1200];
    snprintf(msg, sizeof(msg), "read=%s|write=%s", read_text, write_text);
    chunk(p->sid, "agent_message_chunk", "m2", msg);
}

// One tool call + permission request; `out` gets the picked optionId ("cancelled" / "none").
void ask_once(const char* sid, const char* call_id, const char* title, char* out, u32 cap) {
    char u[256];
    snprintf(u, sizeof(u), "\"sessionUpdate\":\"tool_call\",\"toolCallId\":\"%s\",\"title\":\"%s\",\"kind\":\"execute\",\"status\":\"pending\"", call_id, title);
    update(sid, u);
    Vec<char> perm = {};
    buf_printf(&perm, "{\"sessionId\":\"%s\",\"toolCall\":{\"toolCallId\":\"%s\",\"title\":\"%s\"},\"options\":["
                      "{\"optionId\":\"allow\",\"name\":\"Allow once\",\"kind\":\"allow_once\"},"
                      "{\"optionId\":\"always\",\"name\":\"Always\",\"kind\":\"allow_always\"},"
                      "{\"optionId\":\"reject\",\"name\":\"Reject\",\"kind\":\"reject_once\"}]}", sid, call_id, title);
    JsonDoc* r = request("session/request_permission", perm.data, 15000);
    vec_free(&perm);
    const u32 outcome = r ? json_get(r, json_get(r, 0, "result"), "outcome") : JSON_NONE;
    const char* kind = r ? json_str(r, json_get(r, outcome, "outcome")) : "";
    strncpy_s(out, cap, !strcmp(kind, "selected") ? json_str(r, json_get(r, outcome, "optionId")) : kind[0] ? kind : "none", _TRUNCATE);
    free_doc(r);
}

DWORD WINAPI prompt_thread(void* arg) {
    Prompt* p = (Prompt*)arg;
    char stop[32] = "end_turn";
    if (!strncmp(p->text, "hello", 5)) {
        chunk(p->sid, "agent_thought_chunk", "t1", "thinking about it");
        chunk(p->sid, "agent_message_chunk", "m1", "Hello");
        chunk(p->sid, "agent_message_chunk", "m1", ", world");
        EnterCriticalSection(&g_state);
        char info[1100];
        snprintf(info, sizeof(info), "[%s]", g_new_info);
        LeaveCriticalSection(&g_state);
        chunk(p->sid, "agent_message_chunk", "m3", info);
    } else if (!strncmp(p->text, "files ", 6)) {
        scenario_files(p, stop);
    } else if (!strncmp(p->text, "grep", 4)) {
        // Claude Code's shape: call (pending) → update with output (in_progress) → pause → completed.
        const u32 pause = (u32)atoi(p->text + 4);
        update(p->sid, R"("sessionUpdate":"tool_call","toolCallId":"toolu_g1","title":"grep \"TODO\"","kind":"search","status":"pending","rawInput":{"pattern":"TODO","path":"src"})");
        update(p->sid, R"("sessionUpdate":"tool_call_update","toolCallId":"toolu_g1","status":"in_progress","content":[{"type":"content","content":{"type":"text","text":"src/a.cpp:12: // TODO"}}])");
        for (u32 i = 0; i < pause / 10 && !g_cancel; ++i) Sleep(10);
        update(p->sid, R"("sessionUpdate":"tool_call_update","toolCallId":"toolu_g1","status":"completed","content":[{"type":"content","content":{"type":"text","text":"src/a.cpp:12: // TODO\nsrc/b.cpp:40: // TODO: split"}}])");
        chunk(p->sid, "agent_message_chunk", "g2", "Found 2 TODOs.");
    } else if (!strcmp(p->text, "prcreate")) {
        // Claude Code's Bash row opening a pull request (the CI watch picks the URL from its output).
        update(p->sid, R"("sessionUpdate":"tool_call","toolCallId":"toolu_pr","title":"gh pr create --fill","kind":"execute","status":"pending","rawInput":{"command":"gh pr create --fill"})");
        update(p->sid, R"("sessionUpdate":"tool_call_update","toolCallId":"toolu_pr","status":"completed","content":[{"type":"content","content":{"type":"text","text":"https://github.com/acme/widgets/pull/11"}}])");
        chunk(p->sid, "agent_message_chunk", "pr1", "Opened #11.");
    } else if (!strncmp(p->text, "[CI update", 10)) {
        // A CI report from the app: echoes its summary line.
        const char* nl = strchr(p->text, '\n');
        char msg[300];
        snprintf(msg, sizeof(msg), "ci-heard: %.*s", nl ? (int)strcspn(nl + 1, "\n") : 0, nl ? nl + 1 : "");
        chunk(p->sid, "agent_message_chunk", "ci1", msg);
    } else if (!strcmp(p->text, "permwait")) {
        update(p->sid, "\"sessionUpdate\":\"tool_call\",\"toolCallId\":\"call-9\",\"title\":\"Dangerous\",\"kind\":\"execute\",\"status\":\"pending\"");
        Vec<char> perm = {};
        buf_printf(&perm, "{\"sessionId\":\"%s\",\"toolCall\":{\"toolCallId\":\"call-9\"},\"options\":[{\"optionId\":\"a\",\"name\":\"Allow\",\"kind\":\"allow_once\"}]}", p->sid);
        JsonDoc* r = request("session/request_permission", perm.data, 15000);
        vec_free(&perm);
        const u32 outcome = r ? json_get(r, json_get(r, 0, "result"), "outcome") : JSON_NONE;
        if (r && !strcmp(json_str(r, json_get(r, outcome, "outcome")), "cancelled")) strcpy_s(stop, "cancelled");
        free_doc(r);
    } else if (!strcmp(p->text, "perm2")) {
        char first[32], mode[32], second[32], msg[160];
        ask_once(p->sid, "call-a", "First", first, sizeof(first));
        strncpy_s(mode, g_mode, _TRUNCATE);
        ask_once(p->sid, "call-b", "Second", second, sizeof(second));
        snprintf(msg, sizeof(msg), "first=%s mode=%s second=%s", first, mode, second);
        chunk(p->sid, "agent_message_chunk", "p2", msg);
    } else if (!strcmp(p->text, "wait")) {
        chunk(p->sid, "agent_message_chunk", nullptr, "waiting");
        for (u32 i = 0; i < 1000 && !g_cancel; ++i) Sleep(10);
        if (g_cancel) strcpy_s(stop, "cancelled");
    } else if (!strcmp(p->text, "extras")) {
        update(p->sid, R"("sessionUpdate":"plan","entries":[{"content":"Step one","priority":"high","status":"completed"},{"content":"Step two","priority":"low","status":"pending"}])");
        update(p->sid, R"("sessionUpdate":"usage_update","used":53000,"size":200000,"cost":{"amount":0.045,"currency":"USD"})");
        update(p->sid, R"("sessionUpdate":"session_info_update","title":"Fake title")");
        update(p->sid, R"("sessionUpdate":"mystery_update","x":1)");
        update(p->sid, R"("sessionUpdate":"current_mode_update","currentModeId":"code")");
        Vec<char> u = {};
        app(&u, "\"sessionUpdate\":\"config_option_update\",\"configOptions\":");
        config_json(&u);
        update(p->sid, u.data);
        vec_free(&u);
        strcpy_s(stop, "max_turn_requests");
    } else if (!strcmp(p->text, "info2")) {
        static char cfg[1024], codex_cfg[8192];
        char info[4096];
        cfg[0] = codex_cfg[0] = 0;
        GetEnvironmentVariableA("CLAUDE_CONFIG_DIR", cfg, sizeof(cfg));
        if (!cfg[0]) GetEnvironmentVariableA("CODEX_HOME", cfg, sizeof(cfg));
        GetEnvironmentVariableA("CODEX_CONFIG", codex_cfg, sizeof(codex_cfg));
        EnterCriticalSection(&g_state);
        snprintf(info, sizeof(info), "sid=%s sessions=%u sysmode=%s sys=%s metaappend=%s blocks=%u first=%s cfgdir=%s codexcfg=%.300s", p->sid,
                 g_sessions, g_sys_mode, g_sys_text, g_meta_append, p->blocks, p->first, cfg, codex_cfg);
        LeaveCriticalSection(&g_state);
        chunk(p->sid, "agent_message_chunk", "i2", info);
    } else if (!strncmp(p->text, "background ", 11)) {
        wchar_t cmd[1024];
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        const bool ok = MultiByteToWideChar(CP_UTF8, 0, p->text + 11, -1, cmd, 1024) &&
                        CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        if (ok) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        chunk(p->sid, "agent_message_chunk", nullptr, ok ? "started" : "start failed");
    } else if (!strcmp(p->text, "crash")) {
        fprintf(stderr, "fake-acp: crashing\n");
        fflush(stderr);
        ExitProcess(5);
    } else {
        chunk(p->sid, "agent_message_chunk", nullptr, "unknown scenario");
    }
    char res[64];
    snprintf(res, sizeof(res), "{\"stopReason\":\"%s\"}", stop);
    respond_raw(p->raw_id, res);
    free(p);
    return 0;
}

void raw_id(const JsonDoc* d, u32 n, char* out, u32 cap) {
    Vec<char> m = {};
    JsonWriter w;
    jw_init(&w, &m);
    if (json_kind(d, n) == JSON_STRING) jw_str(&w, json_str(d, n));
    else jw_raw(&w, json_str(d, n), (u32)strlen(json_str(d, n)));
    strncpy_s(out, cap, m.data ? m.data : "null", _TRUNCATE);
    vec_free(&m);
}

void handle(const char* line, u32 len) {
    JsonDoc d = {};
    if (!json_parse(&d, line, len)) {
        json_free(&d);
        return;
    }
    const u32 mn = json_get(&d, 0, "method");
    const u32 idn = json_get(&d, 0, "id");
    const u32 params = json_get(&d, 0, "params");
    if (mn == JSON_NONE) {      // a response to one of our requests
        u64 id = 0;
        json_u64(&d, idn, &id);
        EnterCriticalSection(&g_state);
        for (u32 i = 0; i < 16; ++i) {
            if (g_wait[i].used && g_wait[i].id == id) {
                g_wait[i].doc = d;
                d = {};
                SetEvent(g_wait[i].ev);
            }
        }
        LeaveCriticalSection(&g_state);
        json_free(&d);
        return;
    }
    const char* method = json_str(&d, mn);
    if (idn == JSON_NONE) {
        if (!strcmp(method, "session/cancel")) InterlockedExchange(&g_cancel, 1);
        json_free(&d);
        return;
    }
    char id[80];
    raw_id(&d, idn, id, sizeof(id));
    if (!strcmp(method, "initialize")) {
        Vec<char> r = {};
        buf_printf(&r, R"({"protocolVersion":%u,"agentInfo":{"name":"fake-acp","title":"Fake agent","version":"9.9"},)"
                       R"("agentCapabilities":{"loadSession":%s,"promptCapabilities":{"image":true,"embeddedContext":true},)"
                       R"("mcpCapabilities":{"http":true},"sessionCapabilities":{"additionalDirectories":{},%s"close":{}}},)"
                       R"("authMethods":[{"id":"fake-login","name":"Fake login","description":"Signs in"},{"id":"term","name":"Terminal","type":"terminal","args":["--login"]}]})",
                   g_version, g_no_load ? "false" : "true", g_no_sysprompt ? "" : "\"systemPrompt\":{},");
        respond_raw(id, r.data);
        vec_free(&r);
    } else if (!strcmp(method, "authenticate")) {
        if (!strcmp(json_str(&d, json_get(&d, params, "methodId")), "fake-login")) respond_raw(id, "{}");
        else respond_error(id, -32602, "unknown auth method");
    } else if (g_auth && !strcmp(method, "session/new")) {
        respond_error(id, -32000, "Authentication required");
    } else if (!strcmp(method, "session/new") || !strcmp(method, "session/load")) {
        const bool load = method[8] == 'l';
        {
            const u32 spo = json_get(&d, params, "systemPrompt");
            const u32 spc = json_get(&d, spo, "content");
            EnterCriticalSection(&g_state);
            strncpy_s(g_sys_mode, json_str(&d, json_get(&d, spo, "mode")), _TRUNCATE);
            strncpy_s(g_sys_text, json_str(&d, json_get(&d, json_kind(&d, spc) == JSON_ARRAY ? d.nodes.data[spc].first : JSON_NONE, "text")), _TRUNCATE);
            strncpy_s(g_meta_append, json_str(&d, json_get(&d, json_get(&d, json_get(&d, params, "_meta"), "systemPrompt"), "append")), _TRUNCATE);
            LeaveCriticalSection(&g_state);
        }
        char sid[64];
        if (load) {
            strncpy_s(sid, json_str(&d, json_get(&d, params, "sessionId")), _TRUNCATE);
            chunk(sid, "user_message_chunk", "u0", "earlier question");
            chunk(sid, "agent_message_chunk", "a0", "earlier answer");
        } else {
            snprintf(sid, sizeof(sid), "sess-%u", ++g_sessions);
        }
        const u32 mcp = json_get(&d, params, "mcpServers");
        const u32 first = json_kind(&d, mcp) == JSON_ARRAY ? d.nodes.data[mcp].first : JSON_NONE;
        const u32 sp = json_get(&d, json_get(&d, params, "systemPrompt"), "content");
        const u32 dirs = json_get(&d, params, "additionalDirectories");
        const u32 env0 = json_get(&d, first, "env");
        EnterCriticalSection(&g_state);
        snprintf(g_new_info, sizeof(g_new_info), "cwd=%s mcp=%u first=%s/%s env=%s sys=%s dirs=%u meta=%s",
                 json_str(&d, json_get(&d, params, "cwd")), json_kind(&d, mcp) == JSON_ARRAY ? d.nodes.data[mcp].count : 0,
                 json_str(&d, json_get(&d, first, "name")), json_str(&d, json_get(&d, first, "command")),
                 json_str(&d, json_get(&d, json_kind(&d, env0) == JSON_ARRAY ? d.nodes.data[env0].first : JSON_NONE, "value")),
                 json_str(&d, json_get(&d, json_kind(&d, sp) == JSON_ARRAY ? d.nodes.data[sp].first : JSON_NONE, "text")),
                 json_kind(&d, dirs) == JSON_ARRAY ? d.nodes.data[dirs].count : 0,
                 json_str(&d, json_get(&d, json_get(&d, params, "_meta"), "tag")));
        LeaveCriticalSection(&g_state);
        Vec<char> r = {};
        buf_printf(&r, R"({"sessionId":"%s","modes":{"currentModeId":"%s","availableModes":[{"id":"ask","name":"Ask","description":"Asks first"},{"id":"code","name":"Code"}]},)"
                       R"("models":{"currentModelId":"%s","availableModels":[{"modelId":"m1","name":"Model 1"},{"modelId":"m2","name":"Model 2"}]},"configOptions":)",
                   sid, g_mode, g_model);
        config_json(&r);
        app(&r, "}");
        respond_raw(id, r.data);
        vec_free(&r);
        update(sid, R"("sessionUpdate":"available_commands_update","availableCommands":[{"name":"review","description":"Review code","input":{"hint":"what to review"}},{"name":"init","description":"Init"}])");
    } else if (!strcmp(method, "session/set_mode")) {
        strncpy_s(g_mode, json_str(&d, json_get(&d, params, "modeId")), _TRUNCATE);
        respond_raw(id, "{}");
        char u[128];
        snprintf(u, sizeof(u), "\"sessionUpdate\":\"current_mode_update\",\"currentModeId\":\"%s\"", g_mode);
        update(json_str(&d, json_get(&d, params, "sessionId")), u);
    } else if (!strcmp(method, "session/set_config_option")) {
        const char* cfg = json_str(&d, json_get(&d, params, "configId"));
        if (!strcmp(cfg, "model")) strncpy_s(g_model, json_str(&d, json_get(&d, params, "value")), _TRUNCATE);
        else if (!strcmp(cfg, "mode")) strncpy_s(g_mode, json_str(&d, json_get(&d, params, "value")), _TRUNCATE);
        else if (!strcmp(cfg, "fast")) json_bool(&d, json_get(&d, params, "value"), &g_fast);
        Vec<char> r = {};
        app(&r, "{\"configOptions\":");
        config_json(&r);
        app(&r, "}");
        respond_raw(id, r.data);
        vec_free(&r);
    } else if (!strcmp(method, "session/set_model")) {
        strncpy_s(g_model, json_str(&d, json_get(&d, params, "modelId")), _TRUNCATE);
        respond_raw(id, "{}");
    } else if (!strcmp(method, "session/prompt")) {
        Prompt* p = (Prompt*)calloc(1, sizeof(Prompt));
        strncpy_s(p->raw_id, id, _TRUNCATE);
        strncpy_s(p->sid, json_str(&d, json_get(&d, params, "sessionId")), _TRUNCATE);
        const u32 pr = json_get(&d, params, "prompt");
        const u32 b0 = json_kind(&d, pr) == JSON_ARRAY ? d.nodes.data[pr].first : JSON_NONE;
        strncpy_s(p->first, json_str(&d, json_get(&d, b0, "text")), _TRUNCATE);
        for (u32 b = b0; b != JSON_NONE; b = d.nodes.data[b].next) {
            ++p->blocks;
            if (!strcmp(json_str(&d, json_get(&d, b, "type")), "text")) strncpy_s(p->text, json_str(&d, json_get(&d, b, "text")), _TRUNCATE);
        }
        InterlockedExchange(&g_cancel, 0);
        HANDLE t = CreateThread(nullptr, 0, prompt_thread, p, 0, nullptr);
        if (t) CloseHandle(t);
    } else {
        respond_error(id, -32601, "Method not found");
    }
    json_free(&d);
}

bool is_title_cli(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "--version")) return true;
    return argc >= 2 && (!strcmp(argv[1], "-p") || !strcmp(argv[1], "exec") || !strcmp(argv[1], "--sandbox") ||
                         !strncmp(argv[1], "--print=", 8));
}

int title_cli_main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts("1.0.0");
        return 0;
    }
    DWORD stdin_bytes = 0;
    if (strcmp(argv[1], "--sandbox") != 0 && strncmp(argv[1], "--print=", 8) != 0) {
        char buf[1024];
        for (DWORD got = 0; ReadFile(GetStdHandle(STD_INPUT_HANDLE), buf, sizeof(buf), &got, nullptr) && got;) stdin_bytes += got;
    }
    const char* model = "";
    const char* out_path = "";
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--model") && i + 1 < argc) model = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out_path = argv[++i];
    }
    char log_path[1024] = "";
    if (GetEnvironmentVariableA("ADE_FAKE_TITLE_LOG", log_path, sizeof(log_path)) && log_path[0]) {
        if (FILE* f = fopen(log_path, "ab")) {
            char cdir[256] = "", chome[256] = "";
            GetEnvironmentVariableA("CLAUDE_CONFIG_DIR", cdir, sizeof(cdir));
            GetEnvironmentVariableA("CODEX_HOME", chome, sizeof(chome));
            fputs("args=", f);
            for (int i = 1; i < argc; ++i) {
                if (i > 1) fputc('|', f);
                for (const char* p = argv[i]; *p; ++p) fputc(*p == '\n' || *p == '\r' ? ' ' : *p, f);
            }
            fprintf(f, "|stdin=%lu|claude=%s|codex=%s\n", (unsigned long)stdin_bytes, cdir, chome);
            fclose(f);
        }
    }
    char fail[128] = "";
    if (GetEnvironmentVariableA("ADE_FAKE_TITLE_FAIL_MODEL", fail, sizeof(fail)) && fail[0] && !strcmp(model, fail)) return 1;
    char out[1024] = "Fake AI Title";
    const DWORD n = GetEnvironmentVariableA("ADE_FAKE_TITLE_OUT", out, sizeof(out));
    if (!n || n >= sizeof(out)) strcpy_s(out, "Fake AI Title");
    if (out_path[0]) {
        FILE* f = fopen(out_path, "wb");
        if (!f) return 2;
        fwrite(out, 1, strlen(out), f);
        fclose(f);
    } else {
        DWORD put = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out, (DWORD)strlen(out), &put, nullptr);
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (is_title_cli(argc, argv)) return title_cli_main(argc, argv);
    InitializeCriticalSection(&g_out);
    InitializeCriticalSection(&g_state);
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--version") && i + 1 < argc) g_version = (u32)atoi(argv[i + 1]);
        g_no_sysprompt |= !strcmp(argv[i], "--no-sysprompt");
        g_no_load |= !strcmp(argv[i], "--no-load");
        g_auth |= !strcmp(argv[i], "--auth");
    }
    Vec<char> line = {};
    char buf[4096];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), buf, sizeof(buf), &got, nullptr) || !got) break;
        for (DWORD i = 0; i < got; ++i) {
            if (buf[i] != '\n') {
                vec_push(&line, buf[i]);
                continue;
            }
            if (line.count) handle(line.data, line.count);
            line.count = 0;
        }
    }
    vec_free(&line);
    return 0;
}
