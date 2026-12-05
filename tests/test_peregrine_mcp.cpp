// The "peregrine" MCP server (mcp/peregrine.h) and its gateway (mcp/gateway.h): command classes, then the four tools
// over the fake stdio server standing in for peregrine-cli (add / echo are annotated read-only, the rest not): the
// help index and schemas, routing between query / edit / export, argument checks, one child per caller, a crashed
// child started again, eviction at the limit, idle reaping, cancel.
#include "agent/proc.h"
#include "zc/str.h"
#include "mcp/peregrine.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

namespace {

bool parse(JsonDoc* d, const char* json) { return json_parse(d, json, (u32)strlen(json)); }

u8 cls(const char* tool, bool ro, const char* args = nullptr) {
    JsonDoc d = {};
    const bool has = args && parse(&d, args);
    const u8 c = peregrine_classify(tool, ro, has ? &d : nullptr, 0);
    json_free(&d);
    return c;
}

// Calls one of the server's tools as `caller`; returns the result text (is_error in *err).
const char* call(PeregrineMcp* p, const char* caller, const char* tool, const char* args, bool* err, Vec<char>* keep,
                 const volatile bool* cancel = nullptr) {
    const McpCallCtx ctx = { caller, cancel };
    mcp_call_ctx_set(&ctx);
    McpToolResult r = {};
    mcp_server_call(&p->core, tool, args, (u32)strlen(args), &r);
    mcp_call_ctx_set(nullptr);
    keep->count = 0;
    buf_append(keep, r.text.data ? r.text.data : "", r.text.count);
    vec_push(keep, '\0');
    *err = r.is_error;
    mcp_result_free(&r);
    return keep->data;
}

struct CancelArg {
    volatile bool* flag;
};
DWORD WINAPI cancel_later(void* p) {
    Sleep(200);
    *((CancelArg*)p)->flag = true;
    return 0;
}

}  // namespace

TEST(test_peregrine_classify, "peregrine: command classes (query / edit / export)") {
    CHECK(cls("decompile", true) == GW_QUERY);
    CHECK(cls("list_functions", true, R"({"filter":"main"})") == GW_QUERY);
    CHECK(cls("rename", false) == GW_EDIT);
    CHECK(cls("save", false) == GW_EDIT);
    CHECK(cls("save", false, R"({"path":"C:/x.pgdb"})") == GW_EXPORT);
    CHECK(cls("open_binary", false, R"({"path":"C:/x.exe"})") == GW_QUERY);
    CHECK(cls("open_program", false) == GW_QUERY);
    CHECK(cls("extract_members", false) == GW_EXPORT);
    CHECK(cls("export_patched", false) == GW_EXPORT);
    CHECK(cls("project_create", false) == GW_EXPORT);
    CHECK(cls("export_pseudo_c", false) == GW_QUERY);
    CHECK(cls("export_pseudo_c", false, R"({"function":"main"})") == GW_QUERY);
    CHECK(cls("export_pseudo_c", false, R"({"output":"C:/x.c"})") == GW_EXPORT);
    CHECK(cls("typelib_export", false, R"({"out":"C:/x.h"})") == GW_EXPORT);
    CHECK(cls("export_listing", false, R"({"output":""})") == GW_QUERY);       // empty: nothing to write
    CHECK(cls("emu_run", true, R"({"out":"C:/r.txt"})") == GW_EXPORT);        // any output path writes
}

TEST(test_peregrine_gateway, "peregrine: gateway tools over a fake server — help, routing, children per caller, restart, limits") {
    char exe[1024];
    Vec<char> cmd = {}, t = {};
    cmdline_arg(&cmd, test_fake_exe("ade-fake-mcp.exe", exe, sizeof(exe)));
    GatewayConf limits = {};
    limits.max_children = 3;
    limits.idle_ms = 60 * 1000;
    PeregrineMcp p;
    CHECK(peregrine_mcp_init(&p, cmd.data, "C:/pg-data", &limits));
    CHECK(p.core.tool_count == 4 && !strcmp(p.core.name, "peregrine"));
    CHECK(mcp_server_find(&p.core, "query") && mcp_server_find(&p.core, "query")->hints == MCP_TOOL_READONLY);
    CHECK(mcp_server_find(&p.core, "edit") && mcp_server_find(&p.core, "edit")->hints == MCP_TOOL_EDITS);
    CHECK(mcp_server_find(&p.core, "export") && mcp_server_find(&p.core, "export")->hints == 0);
    bool err = false;

    // help: the index by class (starts the caller's child), then one command's schema.
    const char* r = call(&p, "aa", "help", "{}", &err, &t);
    CHECKF(!err && strstr(r, "commands (11)"), "%s", r);
    const char* add = strstr(r, "  add: The add tool");
    const char* edit = strstr(r, "\nedit: changes the annotation database");
    const char* crash = strstr(r, "  crash: The crash tool");
    CHECKF(add && edit && crash && add < edit && edit < crash, "%s", r);
    CHECK(gateway_child_count(p.gw) == 1);
    r = call(&p, "aa", "help", R"({"tools":["echo","nope"]})", &err, &t);
    CHECKF(!err && strstr(r, "echo (run with query): The echo tool") && strstr(r, "arguments: {") && strstr(r, "\"text\"") &&
           strstr(r, "nope: unknown command"), "%s", r);

    // The children's environment: no crash dialogs, the data dir.
    r = call(&p, "aa", "edit", R"({"tool":"env","args":{"name":"PEREGRINE_NO_CRASH_DIALOG"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "1"), "%s", r);
    r = call(&p, "aa", "edit", R"({"tool":"env","args":{"name":"PEREGRINE_DATA_DIR"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "C:/pg-data"), "%s", r);

    // query runs read-only commands; args may come as an object or a JSON string.
    r = call(&p, "aa", "query", R"({"tool":"echo","args":{"text":"hi there"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "hi there"), "%s", r);
    r = call(&p, "aa", "query", R"({"tool":"add","args":"{\"a\":2,\"b\":3}"})", &err, &t);
    CHECKF(!err && !strcmp(r, "5"), "%s", r);
    // ... and refuses the rest, naming the right tool.
    r = call(&p, "aa", "query", R"({"tool":"env","args":{"name":"PATH"}})", &err, &t);
    CHECKF(err && strstr(r, "changes the analysis database") && strstr(r, "edit tool"), "%s", r);
    r = call(&p, "aa", "edit", R"({"tool":"echo","args":{"text":"x","output":"C:/o.txt"}})", &err, &t);
    CHECKF(err && strstr(r, "writes files") && strstr(r, "export tool"), "%s", r);
    r = call(&p, "aa", "export", R"({"tool":"echo","args":{"text":"exported","output":"C:/o.txt"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "exported"), "%s", r);
    r = call(&p, "aa", "edit", R"({"tool":"echo","args":{"text":"lower class ok"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "lower class ok"), "%s", r);
    // Bad input.
    r = call(&p, "aa", "query", R"({"tool":"ech"})", &err, &t);
    CHECKF(err && strstr(r, "no command \"ech\"") && strstr(r, "Similar: echo"), "%s", r);
    r = call(&p, "aa", "query", R"({})", &err, &t);
    CHECKF(err && strstr(r, "\"tool\" is required"), "%s", r);
    r = call(&p, "aa", "query", R"({"tool":"echo","args":5})", &err, &t);
    CHECKF(err && strstr(r, "must be an object"), "%s", r);
    r = call(&p, "aa", "query", R"({"tool":"echo","args":"[1]"})", &err, &t);
    CHECKF(err && strstr(r, "must be an object"), "%s", r);
    CHECK(gateway_child_count(p.gw) == 1);

    // One child per caller; unknown callers ("") share one.
    r = call(&p, "bb", "query", R"({"tool":"echo","args":{"text":"b"}})", &err, &t);
    CHECK(!err && !strcmp(r, "b"));
    r = call(&p, "", "query", R"({"tool":"echo","args":{"text":"anon"}})", &err, &t);
    CHECK(!err && !strcmp(r, "anon"));
    CHECK(gateway_child_count(p.gw) == 3);

    // A child that died is started again on the caller's next call, which says so.
    call(&p, "bb", "edit", R"({"tool":"crash"})", &err, &t);
    CHECK(err);
    bool restarted = false;
    for (u32 i = 0; i < 50 && !restarted; ++i) {
        r = call(&p, "bb", "query", R"({"tool":"echo","args":{"text":"back"}})", &err, &t);
        restarted = !err && !strncmp(r, "back", 4) && strstr(r, "was restarted");
        if (!restarted) Sleep(50);
    }
    CHECKF(restarted, "%s", r);
    r = call(&p, "bb", "query", R"({"tool":"echo","args":{"text":"again"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "again"), "%s", r);     // the note only once
    CHECK(gateway_child_count(p.gw) == 3);

    // At the limit a new caller takes the least recently used idle child's slot ("aa").
    r = call(&p, "cc", "query", R"({"tool":"echo","args":{"text":"c"}})", &err, &t);
    CHECK(!err && !strcmp(r, "c"));
    CHECK(gateway_child_count(p.gw) == 3);

    // Cancel: a slow command returns once the caller's stop flag is set.
    volatile bool stop = false;
    CancelArg ca = { &stop };
    HANDLE th = CreateThread(nullptr, 0, cancel_later, &ca, 0, nullptr);
    const u64 t0 = GetTickCount64();
    r = call(&p, "cc", "edit", R"({"tool":"slow","args":{"ms":20000}})", &err, &t, &stop);
    CHECKF(err && GetTickCount64() - t0 < 10000, "%s", r);
    if (th) {
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
    }

    // Idle children are reaped. A caller whose child was closed under it (evicted "aa", reaped "bb") gets a fresh
    // one, and its first result says the state is gone; later results don't.
    CHECK(gateway_reap(p.gw, gateway_now_ms()) == 0);
    CHECK(gateway_reap(p.gw, gateway_now_ms() + 61 * 1000) == 3);
    CHECK(gateway_child_count(p.gw) == 0);
    r = call(&p, "aa", "query", R"({"tool":"echo","args":{"text":"fresh"}})", &err, &t);
    CHECKF(!err && !strncmp(r, "fresh", 5) && strstr(r, "was restarted"), "%s", r);
    r = call(&p, "aa", "query", R"({"tool":"echo","args":{"text":"fresh2"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "fresh2"), "%s", r);
    r = call(&p, "bb", "query", R"({"tool":"echo","args":{"text":"b2"}})", &err, &t);
    CHECKF(!err && !strncmp(r, "b2", 2) && strstr(r, "was restarted"), "%s", r);
    r = call(&p, "dd", "query", R"({"tool":"echo","args":{"text":"new"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "new"), "%s", r);       // a first child says nothing
    CHECK(gateway_child_count(p.gw) == 3);

    peregrine_mcp_free(&p);
    CHECK(!p.gw);
    vec_free(&cmd);
    vec_free(&t);
}

TEST(test_peregrine_missing, "peregrine: a server that can't start gives an error result, not a crash") {
    Vec<char> cmd = {}, t = {};
    cmdline_arg(&cmd, "C:\\definitely\\not\\here\\peregrine-cli.exe");
    cmdline_arg(&cmd, "mcp");
    PeregrineMcp p;
    CHECK(peregrine_mcp_init(&p, cmd.data, nullptr, nullptr));
    bool err = false;
    const char* r = call(&p, "aa", "query", R"({"tool":"program_info"})", &err, &t);
    CHECKF(err && strstr(r, "Peregrine isn't available"), "%s", r);
    r = call(&p, "aa", "help", "{}", &err, &t);
    CHECKF(err && strstr(r, "Peregrine isn't available"), "%s", r);
    CHECK(gateway_child_count(p.gw) == 0);
    peregrine_mcp_free(&p);
    char out[1024];
    SetEnvironmentVariableW(L"ADE_PEREGRINE", nullptr);     // a developer's override would be found
    CHECK(!peregrine_find_cli("C:\\definitely\\not\\here", out, sizeof(out)));
    vec_free(&cmd);
    vec_free(&t);
}

// The real peregrine-cli when the build bundled it (<test exe dir>\bin): its tool list classifies as expected and a
// session works end to end on notepad.exe. Its databases and cache go to a temp folder (PEREGRINE_DATA_DIR).
TEST(test_peregrine_real, "peregrine: the bundled peregrine-cli through the gateway (skipped when not bundled)") {
    char bin[1024], cli[1024], data[1024], target[1024];
    test_fake_exe("bin", bin, sizeof(bin));
    snprintf(cli, sizeof(cli), "%s\\peregrine-cli.exe", bin);
    if (GetFileAttributesA(cli) == INVALID_FILE_ATTRIBUTES) return;
    wchar_t sys[MAX_PATH];
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return;
    utf8_from_wide_trunc(target, sizeof(target), sys);
    str_append(target, sizeof(target), "\\notepad.exe");
    if (GetFileAttributesA(target) == INVALID_FILE_ATTRIBUTES) return;
    test_temp_path8("peregrine-real", data, sizeof(data));
    Vec<char> cmd = {}, t = {}, args = {};
    cmdline_arg(&cmd, cli);
    cmdline_arg(&cmd, "mcp");
    PeregrineMcp p;
    CHECK(peregrine_mcp_init(&p, cmd.data, data, nullptr));
    bool err = false;

    const char* r = call(&p, "aa", "help", "{}", &err, &t);
    const char* decomp = strstr(r, "  decompile:");
    const char* edit = strstr(r, "\nedit:");
    const char* rename = strstr(r, "  rename:");
    const char* exp = strstr(r, "\nexport:");
    const char* patched = strstr(r, "  export_patched:");
    CHECKF(!err && decomp && edit && rename && exp && patched && decomp < edit && edit < rename && rename < exp && exp < patched,
           "%.2000s", r);

    JsonWriter w;
    jw_init(&w, &args);
    jw_obj_begin(&w);
    jw_key(&w, "tool");
    jw_str(&w, "open_binary");
    jw_key(&w, "args");
    jw_obj_begin(&w);
    jw_key(&w, "path");
    jw_str(&w, target);
    jw_obj_end(&w);
    jw_obj_end(&w);
    vec_push(&args, '\0');
    r = call(&p, "aa", "query", args.data, &err, &t);
    CHECKF(!err && strstr(r, "PE x86-64"), "%s", r);
    r = call(&p, "aa", "query", R"({"tool":"decompile","args":{"address":"wWinMain"}})", &err, &t);
    CHECKF(!err && strstr(r, "wWinMain("), "%.500s", r);
    r = call(&p, "aa", "query", R"({"tool":"rename","args":{"address":"wWinMain","name":"x"}})", &err, &t);
    CHECKF(err && strstr(r, "edit tool"), "%s", r);
    r = call(&p, "aa", "edit", R"({"tool":"export_patched","args":{"output":"C:/nope.exe"}})", &err, &t);
    CHECKF(err && strstr(r, "export tool"), "%s", r);
    r = call(&p, "aa", "edit", R"({"tool":"rename","args":{"address":"wWinMain","name":"agent_main"}})", &err, &t);
    CHECKF(!err, "%s", r);
    r = call(&p, "aa", "query", R"({"tool":"decompile","args":{"address":"agent_main"}})", &err, &t);
    CHECKF(!err && strstr(r, "agent_main("), "%.500s", r);
    r = call(&p, "aa", "edit", R"({"tool":"undo"})", &err, &t);
    CHECKF(!err, "%s", r);

    peregrine_mcp_free(&p);
    vec_free(&cmd);
    vec_free(&t);
    vec_free(&args);
}
