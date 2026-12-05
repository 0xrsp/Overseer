// MCP hub: configured stdio servers + an in-process server, namespaced snapshot, calls from several threads,
// list_changed refetch, crash → failed (stderr in the message), restart, reconfigure, name sanitizing.
#include "mcp/hub.h"
#include "zc/mcp_server.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

namespace {

void tool_hi(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    mcp_result_printf(out, "hi %s", json_str(a, json_get(a, obj, "who")));
}

const McpToolDef LOCAL_TOOLS[] = {
    { "hi", "Says hi", R"({"type":"object","properties":{"who":{"type":"string"}}})", tool_hi, MCP_TOOL_READONLY },
};
const McpServerCore LOCAL = { "ade", "0.1.0", nullptr, LOCAL_TOOLS, 1, nullptr };

void conf(McpServerConf* c, const char* name, const char* args, const char* env = "") {
    *c = {};
    char exe[1024];
    strncpy_s(c->name, name, _TRUNCATE);
    strncpy_s(c->command, test_fake_exe("ade-fake-mcp.exe", exe, sizeof(exe)), _TRUNCATE);
    strncpy_s(c->args, args, _TRUNCATE);
    strncpy_s(c->env, env, _TRUNCATE);
    c->enabled = true;
}

u8 wait_status(const char* name, u8 want, u32 ms, McpServerStatus* st) {
    const u64 end = GetTickCount64() + ms;
    for (;;) {
        *st = {};
        mcp_hub_find_status(name, st);
        if (st->status == want || GetTickCount64() > end) return st->status;
        Sleep(10);
    }
}

bool snap_has(const McpToolSnapshot* s, const char* name) {
    for (u32 i = 0; i < s->count; ++i)
        if (!strcmp(s->tools[i].name, name)) return true;
    return false;
}

volatile LONG g_notified;
void on_change(void*) { InterlockedIncrement(&g_notified); }

struct Worker {
    u32 index;
    u32 ok, bad;
};

DWORD WINAPI call_worker(void* p) {
    Worker* w = (Worker*)p;
    for (u32 i = 0; i < 15; ++i) {
        char args[96], want[64];
        McpToolResult r;
        const u32 kind = (w->index + i) % 3;
        bool good;
        if (kind == 0) {
            snprintf(args, sizeof(args), "{\"a\":%u,\"b\":%u}", w->index, i);
            snprintf(want, sizeof(want), "%u", w->index + i);
            good = mcp_hub_call("mcp__fake__add", args, (u32)strlen(args), &r) && !strcmp(r.text.data, want);
        } else if (kind == 1) {
            snprintf(args, sizeof(args), "{\"text\":\"t%u-%u\"}", w->index, i);
            snprintf(want, sizeof(want), "t%u-%u", w->index, i);
            good = mcp_hub_call("mcp__legacy_srv___echo", args, (u32)strlen(args), &r) && !strcmp(r.text.data, want);
        } else {
            snprintf(args, sizeof(args), "{\"who\":\"w%u\"}", w->index);
            snprintf(want, sizeof(want), "hi w%u", w->index);
            good = mcp_hub_call("mcp__ade__hi", args, (u32)strlen(args), &r) && !strcmp(r.text.data, want);
        }
        mcp_result_free(&r);
        if (good) ++w->ok;
        else ++w->bad;
    }
    return 0;
}

}  // namespace

TEST(test_mcp_hub_names, "mcp: hub tool names (sanitized, bounded, unique)") {
    char a[80], b[80];
    mcp_hub_tool_name("my server", "do.thing", a, sizeof(a));
    CHECK(!strcmp(a, "mcp__my_server__do_thing"));
    char long_tool[200];
    memset(long_tool, 'x', 150);
    long_tool[150] = 0;
    mcp_hub_tool_name("srv", long_tool, a, sizeof(a));
    long_tool[149] = 'y';
    mcp_hub_tool_name("srv", long_tool, b, sizeof(b));
    CHECK(strlen(a) == 64 && strlen(b) == 64 && strcmp(a, b) && !strncmp(a, "mcp__srv__xxx", 13));
    CHECK(mcp_hub_is_tool("mcp__a__b") && !mcp_hub_is_tool("read") && !mcp_hub_is_tool("mcp_"));
}

TEST(test_mcp_hub, "mcp: hub servers, snapshot, concurrent calls, list_changed, crash, restart") {
    const char* roots[] = { "C:\\proj" };
    mcp_hub_init(roots, 1);
    mcp_hub_set_listener(on_change, nullptr);
    McpServerConf c[3];
    conf(&c[0], "fake", "", "ADE_FAKE_VALUE=from hub\nOTHER=1");
    conf(&c[1], "legacy srv!", "--era\nlegacy");
    conf(&c[2], "off", "");
    c[2].enabled = false;
    CHECK(mcp_hub_add_local("ade", &LOCAL));
    CHECK(!mcp_hub_add_local("ade", &LOCAL));
    mcp_hub_configure(c, 3, nullptr, true);
    McpServerStatus st;
    CHECKF(wait_status("fake", MCP_READY, 15000, &st) == MCP_READY, "fake: %u %s", st.status, st.message);
    CHECK(!strcmp(st.protocol, "2026-07-28") && st.tool_count == 11 && strstr(st.message, "fake-mcp"));
    CHECKF(wait_status("legacy srv!", MCP_READY, 15000, &st) == MCP_READY, "legacy: %u %s", st.status, st.message);
    CHECK(!strcmp(st.protocol, "2025-06-18"));
    CHECK(mcp_hub_find_status("off", &st) && st.status == MCP_STOPPED && !st.enabled);
    CHECK(mcp_hub_find_status("ade", &st) && st.status == MCP_READY && st.local && st.tool_count == 1);
    CHECK(mcp_hub_server_count() == 4);
    CHECK(g_notified > 0);

    McpToolSnapshot* s = mcp_hub_tools();
    CHECK(s && s->count == 23);
    for (u32 i = 1; s && i < s->count; ++i) CHECK(strcmp(s->tools[i - 1].name, s->tools[i].name) < 0);
    CHECK(s && snap_has(s, "mcp__fake__echo") && snap_has(s, "mcp__legacy_srv___echo") && snap_has(s, "mcp__ade__hi"));
    for (u32 i = 0; s && i < s->count; ++i) {
        CHECK(s->specs[i].name == s->tools[i].name && s->specs[i].schema_json && s->specs[i].schema_json[0] == '{');
        if (!strcmp(s->tools[i].name, "mcp__legacy_srv___echo")) CHECK(!strcmp(s->tools[i].tool, "echo") && !strcmp(s->tools[i].server, "legacy srv!"));
    }

    McpToolResult r;
    const char* env_args = "{\"name\":\"ADE_FAKE_VALUE\"}";
    CHECKF(mcp_hub_call("mcp__fake__env", env_args, (u32)strlen(env_args), &r) && !strcmp(r.text.data, "from hub"), "%s", r.text.data);
    mcp_result_free(&r);
    CHECK(!mcp_hub_call("mcp__fake__nothing", "{}", 2, &r) && r.is_error && strstr(r.text.data, "unknown MCP tool"));
    mcp_result_free(&r);
    Vec<char> log = {};
    CHECK(mcp_hub_stderr("fake", &log) && strstr(log.data, "fake-mcp started"));
    vec_free(&log);

    // Several agent threads at once over three servers.
    Worker w[8] = {};
    HANDLE t[8];
    for (u32 i = 0; i < 8; ++i) {
        w[i].index = i;
        t[i] = CreateThread(nullptr, 0, call_worker, &w[i], 0, nullptr);
    }
    WaitForMultipleObjects(8, t, TRUE, 30000);
    u32 ok = 0, bad = 0;
    for (u32 i = 0; i < 8; ++i) {
        ok += w[i].ok;
        bad += w[i].bad;
        CloseHandle(t[i]);
    }
    CHECKF(ok == 120 && bad == 0, "ok %u bad %u", ok, bad);

    // list_changed → refetch → new snapshot (the old one stays valid while held).
    CHECK(mcp_hub_call("mcp__fake__grow", "{}", 2, &r));
    mcp_result_free(&r);
    McpToolSnapshot* s2 = nullptr;
    for (u32 i = 0; i < 500; ++i) {
        s2 = mcp_hub_tools();
        if (s2 && snap_has(s2, "mcp__fake__extra")) break;
        mcp_hub_tools_release(s2);
        s2 = nullptr;
        Sleep(10);
    }
    CHECK(s2 && s2->count == 24 && s2->version > s->version);
    CHECK(mcp_hub_call("mcp__fake__extra", "{}", 2, &r) && !strcmp(r.text.data, "extra!"));
    mcp_result_free(&r);
    mcp_hub_tools_release(s2);

    // Crash → FAILED with the server's last stderr line; its tools disappear.
    CHECK(!mcp_hub_call("mcp__legacy_srv___crash", "{}", 2, &r));
    mcp_result_free(&r);
    CHECKF(wait_status("legacy srv!", MCP_FAILED, 5000, &st) == MCP_FAILED, "status %u", st.status);
    CHECKF(strstr(st.message, "exited (code 3)") && strstr(st.message, "fatal: crashing"), "%s", st.message);
    s2 = mcp_hub_tools();
    CHECK(s2 && !snap_has(s2, "mcp__legacy_srv___echo") && snap_has(s2, "mcp__fake__echo"));
    mcp_hub_tools_release(s2);
    CHECK(!mcp_hub_call("mcp__legacy_srv___echo", "{}", 2, &r));
    mcp_result_free(&r);
    CHECK(s && snap_has(s, "mcp__legacy_srv___echo"));     // old snapshot untouched
    mcp_hub_tools_release(s);

    // Restart brings it back.
    CHECK(mcp_hub_restart("legacy srv!"));
    CHECK(wait_status("legacy srv!", MCP_READY, 15000, &st) == MCP_READY);
    CHECK(mcp_hub_call("mcp__legacy_srv___echo", "{\"text\":\"back\"}", 15, &r) && !strcmp(r.text.data, "back"));
    mcp_result_free(&r);

    // Stop, then reconfigure without "fake": removed; "legacy srv!" keeps running (unchanged).
    CHECK(mcp_hub_stop("fake") && mcp_hub_find_status("fake", &st) && st.status == MCP_STOPPED);
    CHECK(!mcp_hub_call("mcp__fake__echo", "{}", 2, &r));
    mcp_result_free(&r);
    mcp_hub_configure(&c[1], 1, nullptr, false);
    CHECK(!mcp_hub_find_status("fake", &st) && mcp_hub_server_count() == 2);
    CHECK(mcp_hub_find_status("legacy srv!", &st) && st.status == MCP_READY);
    // A server that can't start reports why.
    McpServerConf bad_conf = {};
    strncpy_s(bad_conf.name, "broken", _TRUNCATE);
    strncpy_s(bad_conf.command, "C:\\no\\such\\ade-server.exe", _TRUNCATE);
    bad_conf.enabled = true;
    McpServerConf both[2] = { c[1], bad_conf };
    mcp_hub_configure(both, 2, nullptr, true);
    CHECK(wait_status("broken", MCP_FAILED, 5000, &st) == MCP_FAILED && strstr(st.message, "can't start"));
    mcp_hub_shutdown();
    CHECK(mcp_hub_server_count() == 0);
}

TEST(test_mcp_hub_remove_local, "mcp: hub add / remove / re-add in-process server") {
    mcp_hub_init(nullptr, 0);
    g_notified = 0;
    mcp_hub_set_listener(on_change, nullptr);

    CHECK(!mcp_hub_remove_local("ade"));
    CHECK(!mcp_hub_remove_local(nullptr));
    CHECK(!mcp_hub_remove_local(""));

    CHECK(mcp_hub_add_local("ade", &LOCAL));
    const u32 ver1 = mcp_hub_version();
    McpServerStatus st;
    CHECK(mcp_hub_find_status("ade", &st) && st.local && st.status == MCP_READY);
    McpToolSnapshot* s1 = mcp_hub_tools();
    CHECK(s1 && snap_has(s1, "mcp__ade__hi"));

    // A configured server cannot be removed with mcp_hub_remove_local.
    McpServerConf c = {};
    strncpy_s(c.name, "other", _TRUNCATE);
    strncpy_s(c.command, "C:\\no\\such\\srv.exe", _TRUNCATE);
    c.enabled = false;
    mcp_hub_configure(&c, 1, nullptr, false);
    CHECK(!mcp_hub_remove_local("other"));
    CHECK(mcp_hub_find_status("other", &st));

    // Removing the local server drops it from status and snapshot, bumps version and notifies listener.
    const LONG before = g_notified;
    CHECK(mcp_hub_remove_local("ade"));
    CHECK(g_notified > before);
    CHECK(mcp_hub_version() > ver1);
    CHECK(!mcp_hub_find_status("ade", &st));
    CHECK(!mcp_hub_remove_local("ade"));
    McpToolSnapshot* s2 = mcp_hub_tools();
    CHECK(s2 && !snap_has(s2, "mcp__ade__hi"));
    McpToolResult r;
    CHECK(!mcp_hub_call("mcp__ade__hi", "{}", 2, &r) && r.is_error);
    mcp_result_free(&r);
    // Previously held snapshot stays valid.
    CHECK(snap_has(s1, "mcp__ade__hi"));
    mcp_hub_tools_release(s1);
    mcp_hub_tools_release(s2);

    // Re-adding works cleanly.
    CHECK(mcp_hub_add_local("ade", &LOCAL));
    CHECK(mcp_hub_call("mcp__ade__hi", "{\"who\":\"back\"}", 14, &r) && !strcmp(r.text.data, "hi back"));
    mcp_result_free(&r);

    mcp_hub_shutdown();
}
