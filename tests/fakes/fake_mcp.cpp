// ade-fake-mcp: scripted stdio MCP server for the tests (never shipped).
//   --era dual|modern|legacy   protocol eras served (default dual)
//   --page N                   tools per tools/list page (default 3)
//   --silent-probe             legacy: ignore server/discover instead of answering an error
// Tools: echo {text}, add {a,b}, image, slow {ms} (honors notifications/cancelled), fail (isError), rpc_error
// (JSON-RPC error), grow (adds tool "extra" + list_changed), crash (exits 3), resource (resource + link blocks),
// env {name}, cwd. Every tools/call runs on its own thread.
#include "core/json.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {

enum Era { ERA_DUAL, ERA_MODERN, ERA_LEGACY };

const char* const MODERN = "2026-07-28";
const char PNG_B64[] = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAwS2OUAAAAABJRU5ErkJggg==";

CRITICAL_SECTION g_out;
CRITICAL_SECTION g_state;
Era g_era = ERA_DUAL;
u32 g_page = 3;
bool g_silent_probe;
bool g_extra;                   // "grow" was called
char g_listen_id[80];           // modern subscription (raw JSON id), "" = none
char g_cancelled[64][80];       // raw ids of cancelled requests
u32 g_cancel_count;

struct Id {
    char raw[80];               // as JSON ("7" or "\"x\"")
};

void raws(JsonWriter* w, const char* s) { jw_raw(w, s, (u32)strlen(s)); }

void out_line(Vec<char>* m) {
    EnterCriticalSection(&g_out);
    buf_append(m, "\n", 1);
    DWORD put = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), m->data, m->count, &put, nullptr);
    LeaveCriticalSection(&g_out);
}

void begin(JsonWriter* w, Vec<char>* m, const Id* id) {
    jw_init(w, m);
    jw_obj_begin(w);
    jw_key(w, "jsonrpc");
    jw_str(w, "2.0");
    jw_key(w, "id");
    jw_raw(w, id->raw, (u32)strlen(id->raw));
}

void send_error(const Id* id, i64 code, const char* msg, const char* data = nullptr) {
    Vec<char> m = {};
    JsonWriter w;
    begin(&w, &m, id);
    jw_key(&w, "error");
    jw_obj_begin(&w);
    jw_key(&w, "code");
    jw_i64(&w, code);
    jw_key(&w, "message");
    jw_str(&w, msg);
    if (data) {
        jw_key(&w, "data");
        jw_raw(&w, data, (u32)strlen(data));
    }
    jw_obj_end(&w);
    jw_obj_end(&w);
    out_line(&m);
    vec_free(&m);
}

// Opens "result":{ (+ resultType for modern requests). Caller writes members, then end_result.
void begin_result(JsonWriter* w, Vec<char>* m, const Id* id, bool modern) {
    begin(w, m, id);
    jw_key(w, "result");
    jw_obj_begin(w);
    if (modern) {
        jw_key(w, "resultType");
        jw_str(w, "complete");
    }
}

void end_result(JsonWriter* w, Vec<char>* m) {
    jw_obj_end(w);
    jw_obj_end(w);
    out_line(m);
    vec_free(m);
}

void notify(const char* method, bool with_sub) {
    Vec<char> m = {};
    JsonWriter w;
    jw_init(&w, &m);
    jw_obj_begin(&w);
    jw_key(&w, "jsonrpc");
    jw_str(&w, "2.0");
    jw_key(&w, "method");
    jw_str(&w, method);
    jw_key(&w, "params");
    jw_obj_begin(&w);
    if (with_sub) {
        jw_key(&w, "_meta");
        jw_obj_begin(&w);
        jw_key(&w, "io.modelcontextprotocol/subscriptionId");
        EnterCriticalSection(&g_state);
        jw_raw(&w, g_listen_id, (u32)strlen(g_listen_id));
        LeaveCriticalSection(&g_state);
        jw_obj_end(&w);
    }
    jw_obj_end(&w);
    jw_obj_end(&w);
    out_line(&m);
    vec_free(&m);
}

bool is_cancelled(const Id* id) {
    EnterCriticalSection(&g_state);
    bool c = false;
    for (u32 i = 0; i < g_cancel_count && !c; ++i) c = !strcmp(g_cancelled[i], id->raw);
    LeaveCriticalSection(&g_state);
    return c;
}

struct Tool {
    const char* name;
    const char* schema;
    bool read_only;             // annotations.readOnlyHint
};
const Tool TOOLS[] = {
    { "add", R"({"type":"object","properties":{"a":{"type":"number"},"b":{"type":"number"}},"required":["a","b"]})", true },
    { "crash", R"({"type":"object"})" },
    { "cwd", R"({"type":"object"})" },
    { "echo", R"({ "type": "object",  "properties": { "text": { "type": "string" } } })", true },
    { "env", R"({"type":"object","properties":{"name":{"type":"string"}}})" },
    { "fail", R"({"type":"object"})" },
    { "grow", R"({"type":"object"})" },
    { "image", R"({"type":"object"})" },
    { "resource", R"({"type":"object"})" },
    { "rpc_error", R"({"type":"object"})" },
    { "slow", R"({"type":"object","properties":{"ms":{"type":"integer"}}})" },
    { "extra", R"({"type":"object"})" },
};

void tools_list(const JsonDoc* d, u32 params, const Id* id, bool modern) {
    const u32 total = g_extra ? (u32)ARRAY_COUNT(TOOLS) : (u32)ARRAY_COUNT(TOOLS) - 1;
    u32 start = 0;
    const u32 cur = json_get(d, params, "cursor");
    if (cur != JSON_NONE) {
        const char* s = json_str(d, cur);
        if (strncmp(s, "page-", 5)) {
            send_error(id, -32602, "bad cursor");
            return;
        }
        start = (u32)atoi(s + 5);
    }
    Vec<char> m = {};
    JsonWriter w;
    begin_result(&w, &m, id, modern);
    jw_key(&w, "tools");
    jw_arr_begin(&w);
    u32 i = start;
    for (; i < total && i < start + g_page; ++i) {
        jw_obj_begin(&w);
        jw_key(&w, "name");
        jw_str(&w, TOOLS[i].name);
        jw_key(&w, "description");
        char desc[64];
        snprintf(desc, sizeof(desc), "The %s tool", TOOLS[i].name);
        jw_str(&w, desc);
        jw_key(&w, "inputSchema");
        jw_raw(&w, TOOLS[i].schema, (u32)strlen(TOOLS[i].schema));
        if (TOOLS[i].read_only) {
            jw_key(&w, "annotations");
            raws(&w, R"({"readOnlyHint":true})");
        }
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    if (i < total) {
        char next[32];
        snprintf(next, sizeof(next), "page-%u", i);
        jw_key(&w, "nextCursor");
        jw_str(&w, next);
    }
    if (modern) {
        jw_key(&w, "ttlMs");
        jw_u64(&w, 1000);
        jw_key(&w, "cacheScope");
        jw_str(&w, "private");
    }
    end_result(&w, &m);
}

struct CallJob {
    JsonDoc doc;
    u32 params;
    Id id;
    bool modern;
};

void text_result(const Id* id, bool modern, const char* text, bool is_error) {
    Vec<char> m = {};
    JsonWriter w;
    begin_result(&w, &m, id, modern);
    jw_key(&w, "content");
    jw_arr_begin(&w);
    jw_obj_begin(&w);
    jw_key(&w, "type");
    jw_str(&w, "text");
    jw_key(&w, "text");
    jw_str(&w, text);
    jw_obj_end(&w);
    jw_arr_end(&w);
    jw_key(&w, "isError");
    jw_bool(&w, is_error);
    end_result(&w, &m);
}

DWORD WINAPI call_thread(void* p) {
    CallJob* j = (CallJob*)p;
    const JsonDoc* d = &j->doc;
    const char* name = json_str(d, json_get(d, j->params, "name"));
    const u32 args = json_get(d, j->params, "arguments");
    char buf[1024];
    if (!strcmp(name, "echo")) {
        text_result(&j->id, j->modern, json_str(d, json_get(d, args, "text")), false);
    } else if (!strcmp(name, "add")) {
        const JsonNode* a = json_node(d, json_get(d, args, "a"));
        const JsonNode* b = json_node(d, json_get(d, args, "b"));
        snprintf(buf, sizeof(buf), "%g", (a ? a->num : 0) + (b ? b->num : 0));
        text_result(&j->id, j->modern, buf, false);
    } else if (!strcmp(name, "image")) {
        Vec<char> m = {};
        JsonWriter w;
        begin_result(&w, &m, &j->id, j->modern);
        jw_key(&w, "content");
        jw_arr_begin(&w);
        jw_obj_begin(&w);
        jw_key(&w, "type");
        jw_str(&w, "text");
        jw_key(&w, "text");
        jw_str(&w, "a pixel");
        jw_obj_end(&w);
        jw_obj_begin(&w);
        jw_key(&w, "type");
        jw_str(&w, "image");
        jw_key(&w, "data");
        jw_str(&w, PNG_B64);
        jw_key(&w, "mimeType");
        jw_str(&w, "image/png");
        jw_obj_end(&w);
        jw_arr_end(&w);
        end_result(&w, &m);
    } else if (!strcmp(name, "slow")) {
        u64 ms = 0;
        json_u64(d, json_get(d, args, "ms"), &ms);
        const u64 end = GetTickCount64() + ms;
        bool cancelled = false;
        while (GetTickCount64() < end && !(cancelled = is_cancelled(&j->id))) Sleep(10);
        if (!cancelled) text_result(&j->id, j->modern, "slow done", false);
        else fprintf(stderr, "slow cancelled\n");
    } else if (!strcmp(name, "fail")) {
        text_result(&j->id, j->modern, "it failed", true);
    } else if (!strcmp(name, "rpc_error")) {
        send_error(&j->id, -32000, "boom");
    } else if (!strcmp(name, "grow")) {
        EnterCriticalSection(&g_state);
        g_extra = true;
        const bool sub = g_listen_id[0] != 0;
        LeaveCriticalSection(&g_state);
        text_result(&j->id, j->modern, "grown", false);
        if (!j->modern || sub) notify("notifications/tools/list_changed", sub);
    } else if (!strcmp(name, "crash")) {
        fprintf(stderr, "fatal: crashing on request\n");
        fflush(stderr);
        ExitProcess(3);
    } else if (!strcmp(name, "resource")) {
        Vec<char> m = {};
        JsonWriter w;
        begin_result(&w, &m, &j->id, j->modern);
        jw_key(&w, "content");
        raws(&w, R"([{"type":"resource","resource":{"uri":"file:///x.txt","mimeType":"text/plain","text":"inside"}},)"
                 R"({"type":"resource_link","uri":"file:///y.bin","name":"y.bin"},{"type":"audio","data":"AAAA","mimeType":"audio/wav"}])");
        end_result(&w, &m);
    } else if (!strcmp(name, "env")) {
        char v[512] = "";
        GetEnvironmentVariableA(json_str(d, json_get(d, args, "name")), v, sizeof(v));
        text_result(&j->id, j->modern, v, false);
    } else if (!strcmp(name, "cwd")) {
        GetCurrentDirectoryA(sizeof(buf), buf);
        text_result(&j->id, j->modern, buf, false);
    } else if (!strcmp(name, "extra") && g_extra) {
        text_result(&j->id, j->modern, "extra!", false);
    } else {
        snprintf(buf, sizeof(buf), "Unknown tool: %s", name);
        send_error(&j->id, -32602, buf);
    }
    json_free(&j->doc);
    free(j);
    return 0;
}

void raw_id(const JsonDoc* d, u32 n, Id* out) {
    Vec<char> m = {};
    JsonWriter w;
    jw_init(&w, &m);
    if (json_kind(d, n) == JSON_STRING) jw_str(&w, json_str(d, n));
    else jw_raw(&w, json_str(d, n), (u32)strlen(json_str(d, n)));
    strncpy_s(out->raw, m.data ? m.data : "null", _TRUNCATE);
    vec_free(&m);
}

void handle(const char* line, u32 len) {
    JsonDoc d = {};
    if (!json_parse(&d, line, len)) {
        fprintf(stderr, "fake-mcp: bad json\n");
        json_free(&d);
        return;
    }
    const char* method = json_str(&d, json_get(&d, 0, "method"));
    const u32 idn = json_get(&d, 0, "id");
    const u32 params = json_get(&d, 0, "params");
    if (idn == JSON_NONE) {
        if (!strcmp(method, "notifications/cancelled")) {
            Id c;
            raw_id(&d, json_get(&d, params, "requestId"), &c);
            EnterCriticalSection(&g_state);
            if (g_cancel_count < 64) strncpy_s(g_cancelled[g_cancel_count++], c.raw, _TRUNCATE);
            if (!strcmp(c.raw, g_listen_id)) g_listen_id[0] = 0;
            LeaveCriticalSection(&g_state);
        }
        json_free(&d);
        return;
    }
    Id id;
    raw_id(&d, idn, &id);
    const u32 ver = json_get(&d, json_get(&d, params, "_meta"), "io.modelcontextprotocol/protocolVersion");
    bool modern = false;
    if (ver != JSON_NONE && g_era != ERA_LEGACY) {
        if (strcmp(json_str(&d, ver), MODERN)) {
            send_error(&id, -32022, "Unsupported protocol version", R"({"supported":["2026-07-28"]})");
            json_free(&d);
            return;
        }
        modern = true;
    }
    if (g_era == ERA_MODERN && !modern) {
        send_error(&id, -32602, "missing _meta (this server speaks 2026-07-28 only)");
    } else if (!strcmp(method, "server/discover")) {
        if (!modern) {
            if (!g_silent_probe) send_error(&id, -32601, "Method not found");
        } else {
            Vec<char> m = {};
            JsonWriter w;
            begin_result(&w, &m, &id, true);
            jw_key(&w, "supportedVersions");
            raws(&w, g_era == ERA_DUAL ? R"(["2026-07-28","2025-11-25"])" : R"(["2026-07-28"])");
            jw_key(&w, "capabilities");
            raws(&w, R"({"tools":{"listChanged":true}})");
            jw_key(&w, "_meta");
            raws(&w, R"({"io.modelcontextprotocol/serverInfo":{"name":"fake-mcp","version":"1.0"}})");
            jw_key(&w, "ttlMs");
            jw_u64(&w, 1000);
            jw_key(&w, "cacheScope");
            jw_str(&w, "private");
            end_result(&w, &m);
        }
    } else if (!strcmp(method, "initialize")) {
        Vec<char> m = {};
        JsonWriter w;
        begin_result(&w, &m, &id, false);
        jw_key(&w, "protocolVersion");
        jw_str(&w, "2025-06-18");
        jw_key(&w, "capabilities");
        raws(&w, R"({"tools":{"listChanged":true}})");
        jw_key(&w, "serverInfo");
        raws(&w, R"({"name":"fake-mcp","version":"1.0"})");
        end_result(&w, &m);
    } else if (!strcmp(method, "ping")) {
        Vec<char> m = {};
        JsonWriter w;
        begin_result(&w, &m, &id, modern);
        end_result(&w, &m);
    } else if (!strcmp(method, "tools/list")) {
        tools_list(&d, params, &id, modern);
    } else if (!strcmp(method, "tools/call")) {
        CallJob* j = (CallJob*)calloc(1, sizeof(CallJob));
        j->doc = d;
        d = {};
        j->params = params;
        j->id = id;
        j->modern = modern;
        HANDLE t = CreateThread(nullptr, 0, call_thread, j, 0, nullptr);
        if (t) CloseHandle(t);
    } else if (!strcmp(method, "subscriptions/listen") && modern) {
        EnterCriticalSection(&g_state);
        strncpy_s(g_listen_id, id.raw, _TRUNCATE);
        LeaveCriticalSection(&g_state);
        notify("notifications/subscriptions/acknowledged", true);
    } else {
        send_error(&id, -32601, "Method not found");
    }
    json_free(&d);
}

}  // namespace

int main(int argc, char** argv) {
    InitializeCriticalSection(&g_out);
    InitializeCriticalSection(&g_state);
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--era") && i + 1 < argc) {
            ++i;
            g_era = !strcmp(argv[i], "modern") ? ERA_MODERN : !strcmp(argv[i], "legacy") ? ERA_LEGACY : ERA_DUAL;
        } else if (!strcmp(argv[i], "--page") && i + 1 < argc) {
            g_page = (u32)atoi(argv[++i]);
            if (!g_page) g_page = 1;
        } else if (!strcmp(argv[i], "--silent-probe")) {
            g_silent_probe = true;
        }
    }
    fprintf(stderr, "fake-mcp started\n");
    fflush(stderr);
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
