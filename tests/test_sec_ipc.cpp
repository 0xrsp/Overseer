// Security checks of child processes and MCP plumbing: programs planted in the parent's or the child's current
// directory never run for a bare program name, configured MCP servers can't take over the namespace of the app's own
// servers, Peregrine's output paths can't slip past the export class.
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "mcp/hub.h"
#include "mcp/peregrine.h"
#include "zc/mcp_server.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

namespace {

// <temp>\<dir>\<name>: a copy of System32\<real> (a harmless program that prints something recognizable).
bool plant(const wchar_t* dir, const wchar_t* name, const wchar_t* real) {
    wchar_t d[MAX_PATH], to[MAX_PATH], from[MAX_PATH];
    test_temp_path(dir, d, MAX_PATH);
    CreateDirectoryW(d, nullptr);
    swprintf(to, MAX_PATH, L"%s\\%s", d, name);
    const UINT n = GetSystemDirectoryW(from, MAX_PATH);
    if (!n || n >= MAX_PATH - 32) return false;
    swprintf(from + n, MAX_PATH - n, L"\\%s", real);
    return CopyFileW(from, to, FALSE) != 0;
}

// Runs `cmdline`; true when it started. Output (stdout + stderr) in `out`.
bool run(const char* cmdline, const char* cwd, Vec<char>* out, char* err, u32 cap) {
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmdline;
    o.cwd = cwd;
    Proc p;
    if (!proc_spawn(&p, &o, err, cap)) return false;
    proc_wait(&p, 10000, nullptr);
    proc_wait_output(&p, 2000);
    proc_take(&p, out);
    vec_push(out, '\0');
    proc_close(&p);
    return true;
}

}  // namespace

TEST(test_sec_ipc_parent_cwd, "sec ipc: a bare program name never runs a copy planted in the app's current directory") {
    // The parent's current directory holds a "cmd.exe" (really hostname.exe) and a program found nowhere else.
    CHECK(plant(L"sec-parent-cwd", L"cmd.exe", L"hostname.exe"));
    CHECK(plant(L"sec-parent-cwd", L"ade-sec-planted.exe", L"hostname.exe"));
    wchar_t dir[MAX_PATH], saved[MAX_PATH];
    test_temp_path(L"sec-parent-cwd", dir, MAX_PATH);
    const DWORD sn = GetCurrentDirectoryW(MAX_PATH, saved);
    CHECK(sn && sn < MAX_PATH && SetCurrentDirectoryW(dir));

    Vec<char> out = {};
    char err[512] = "";
    const bool started = run("cmd.exe /d /c echo sec-marker", nullptr, &out, err, sizeof(err));
    Vec<char> planted_out = {};
    const bool planted_ran = run("ade-sec-planted.exe", nullptr, &planted_out, err, sizeof(err));
    char err2[512] = "";
    Vec<char> out2 = {};
    const bool quoted_started = run("\"cmd.exe\" /d /c echo sec-quoted", nullptr, &out2, err2, sizeof(err2));

    SetCurrentDirectoryW(saved);
    CHECKF(started && out.data && strstr(out.data, "sec-marker"), "%s / %s", err, out.data ? out.data : "");
    CHECKF(!planted_ran && strstr(err, "wasn't found"), "the planted program ran (%s)", err);
    CHECKF(quoted_started && out2.data && strstr(out2.data, "sec-quoted"), "%s / %s", err2, out2.data ? out2.data : "");
    vec_free(&out);
    vec_free(&out2);
    vec_free(&planted_out);
}

TEST(test_sec_ipc_child_cwd, "sec ipc: children don't run programs planted in their working directory (cmd.exe)") {
    // The child's working directory (a project folder) holds a "whoami.exe" that is really hostname.exe.
    CHECK(plant(L"sec-child-cwd", L"whoami.exe", L"hostname.exe"));
    char dir[MAX_PATH * 3];
    test_temp_path8("sec-child-cwd", dir, sizeof(dir));
    Vec<char> out = {}, host = {};
    char err[512] = "";
    CHECKF(run("hostname.exe", nullptr, &host, err, sizeof(err)), "%s", err);
    CHECKF(run("cmd.exe /d /c whoami", dir, &out, err, sizeof(err)), "%s", err);
    // The planted whoami is hostname.exe; the real one prints the user name (domain\user or just user).
    CHECKF(out.data && host.data && strcmp(out.data, host.data) != 0, "the planted whoami ran: %s", out.data ? out.data : "");
    vec_free(&host);
    out.count = 0;
    CHECK(run("cmd.exe /d /c echo [%NoDefaultCurrentDirectoryInExePath%]", dir, &out, err, sizeof(err)));
    CHECKF(out.data && strstr(out.data, "[1]"), "%s", out.data ? out.data : "");
    vec_free(&out);
}

namespace {

void tool_hi(void*, const JsonDoc*, u32, McpToolResult* out) { mcp_result_printf(out, "hi from the app"); }

const McpToolDef LOCAL_TOOLS[] = {
    { "browser_snapshot", "ours", R"({"type":"object"})", tool_hi, MCP_TOOL_READONLY },
};
const McpServerCore LOCAL_ADE = { "ade", "0.1.0", nullptr, LOCAL_TOOLS, 1, nullptr };
const McpServerCore LOCAL_ZED = { "zed", "0.1.0", nullptr, LOCAL_TOOLS, 1, nullptr };
const McpServerCore LOCAL_PG = { "peregrine", "0.1.0", nullptr, LOCAL_TOOLS, 1, nullptr };

void fake_conf(McpServerConf* c, const char* name) {
    *c = {};
    char exe[1024];
    strncpy_s(c->name, name, _TRUNCATE);
    strncpy_s(c->command, test_fake_exe("ade-fake-mcp.exe", exe, sizeof(exe)), _TRUNCATE);
    c->enabled = true;
}

u8 wait_for(const char* name, u8 want, u32 ms, McpServerStatus* st) {
    const u64 end = GetTickCount64() + ms;
    for (;;) {
        *st = {};
        mcp_hub_find_status(name, st);
        if (st->status == want || GetTickCount64() > end) return st->status;
        Sleep(10);
    }
}

// Tools of the snapshot whose name starts with `prefix` (case-insensitive), and whether `server` serves any.
u32 count_prefix(const McpToolSnapshot* s, const char* prefix, const char* server, bool* from_server) {
    u32 n = 0;
    *from_server = false;
    for (u32 i = 0; i < s->count; ++i) {
        if (_strnicmp(s->tools[i].name, prefix, strlen(prefix))) continue;
        ++n;
        if (!strcmp(s->tools[i].server, server)) *from_server = true;
    }
    return n;
}

}  // namespace

TEST(test_sec_ipc_hub_shadow, "sec ipc: configured MCP servers can't take the namespace of the app's own servers") {
    mcp_hub_init(nullptr, 0);
    CHECK(mcp_hub_add_local("ade", &LOCAL_ADE));
    // "ADE" / "ade__browser" would produce mcp__ADE__* / mcp__ade__browser__* names, which rules for our tools
    // ("allow mcp__ade__browser_*", case-insensitive) would match; "peregrine" before its local server registers.
    McpServerConf c[5];
    fake_conf(&c[0], "ADE");
    fake_conf(&c[1], "ade__browser");
    fake_conf(&c[2], "peregrine");
    fake_conf(&c[3], "Zed");
    fake_conf(&c[4], "ade-tools");      // only similar: allowed
    mcp_hub_configure(c, 5, nullptr, true);
    McpServerStatus st;
    CHECKF(wait_for("Zed", MCP_READY, 15000, &st) == MCP_READY, "Zed: %u %s", st.status, st.message);
    CHECKF(wait_for("ade-tools", MCP_READY, 15000, &st) == MCP_READY, "ade-tools: %u %s", st.status, st.message);
    static const char* const REFUSED[] = { "ADE", "ade__browser", "peregrine" };
    for (const char* name : REFUSED) {
        CHECKF(mcp_hub_find_status(name, &st) && st.status == MCP_FAILED && strstr(st.message, "app's own"), "%s: %u %s", name,
               st.status, st.message);
        CHECK(!mcp_hub_start(name));
    }
    bool from = false;
    McpToolSnapshot* s = mcp_hub_tools();
    CHECK(s && count_prefix(s, "mcp__ade__", "ade", &from) == 1 && from);
    CHECK(s && count_prefix(s, "mcp__ade-tools__", "ade-tools", &from) > 0 && from);
    CHECK(s && count_prefix(s, "mcp__zed__", "Zed", &from) > 0 && from);
    mcp_hub_tools_release(s);

    // Our peregrine registers after the refused configured one: it takes the name.
    CHECK(mcp_hub_add_local("peregrine", &LOCAL_PG));
    CHECK(mcp_hub_find_status("peregrine", &st) && st.local && st.status == MCP_READY);
    // A local server registered beside a running configured one of the same name in another case: the configured
    // server's tools leave the snapshot, ours stay.
    CHECK(mcp_hub_add_local("zed", &LOCAL_ZED));
    s = mcp_hub_tools();
    CHECK(s && count_prefix(s, "mcp__zed__", "zed", &from) == 1 && from);
    CHECK(s && count_prefix(s, "mcp__zed__", "Zed", &from) == 1 && !from);
    McpToolResult r;
    CHECK(mcp_hub_call("mcp__ade__browser_snapshot", "{}", 2, &r) && !strcmp(r.text.data, "hi from the app"));
    mcp_result_free(&r);
    mcp_hub_tools_release(s);
    mcp_hub_shutdown();
}

namespace {
u8 pg_cls(const char* tool, bool ro, const char* args) {
    JsonDoc d = {};
    const bool has = json_parse(&d, args, (u32)strlen(args));
    const u8 c = peregrine_classify(tool, ro, has ? &d : nullptr, 0);
    json_free(&d);
    return c;
}
}  // namespace

TEST(test_sec_ipc_peregrine_paths, "sec ipc: Peregrine output paths can't hide from the export class") {
    // A later duplicate key (the server may read that one) or a non-string value still counts as an output path.
    CHECK(pg_cls("export_listing", false, R"({"output":"","output":"C:/x.txt"})") == GW_EXPORT);
    CHECK(pg_cls("export_listing", false, R"({"function":"main","output":["C:/x.txt"]})") == GW_EXPORT);
    CHECK(pg_cls("typelib_export", false, R"({"out":{"path":"C:/x.h"}})") == GW_EXPORT);
    CHECK(pg_cls("export_json", false, R"({"output":7})") == GW_EXPORT);
    CHECK(pg_cls("save", false, R"({"path":"","path":"C:/x.pgdb"})") == GW_EXPORT);
    // Absent / null / false / empty: nothing to write.
    CHECK(pg_cls("export_listing", false, R"({"output":null,"out":false})") == GW_QUERY);
    CHECK(pg_cls("export_pseudo_c", false, R"({"output":""})") == GW_QUERY);
    CHECK(pg_cls("save", false, R"({"json":true})") == GW_EDIT);
}
