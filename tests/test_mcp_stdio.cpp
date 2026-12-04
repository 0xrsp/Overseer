// MCP client over stdio against ade-fake-mcp: era detection (modern / legacy / silent probe), paginated tools/list,
// calls and result conversion, cancel, timeout, list_changed, crash, env / cwd.
#include "agent/proc.h"
#include "mcp/client.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

// tests/fakes exes sit next to ade-tests.exe (cmake/test_fakes.cmake). Shared with the other MCP / ACP test files.
const char* test_fake_exe(const char* name, char* buf, u32 cap) {
    wchar_t w[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, w, MAX_PATH);
    wchar_t* slash = n ? wcsrchr(w, L'\\') : nullptr;
    if (slash) slash[1] = 0;
    char dir[MAX_PATH * 3] = "";
    WideCharToMultiByte(CP_UTF8, 0, w, -1, dir, sizeof(dir), nullptr, nullptr);
    snprintf(buf, cap, "%s%s", dir, name);
    return buf;
}

namespace {

struct Events {
    HANDLE changed;             // auto-reset
    HANDLE closed;              // manual
    volatile LONG changes;
    char why[256];
};

void ev_changed(void* user) {
    Events* e = (Events*)user;
    InterlockedIncrement(&e->changes);
    SetEvent(e->changed);
}

void ev_closed(void* user, const char* why) {
    Events* e = (Events*)user;
    strncpy_s(e->why, why, _TRUNCATE);
    SetEvent(e->closed);
}

void events_init(Events* e) {
    *e = {};
    e->changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    e->closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

void events_free(Events* e) {
    CloseHandle(e->changed);
    CloseHandle(e->closed);
}

McpClient* start_fake(const char* args, Events* e, char* err, u32 cap, u32 probe_ms = 0, const char* const* env = nullptr,
                      u32 env_count = 0, const char* cwd = nullptr) {
    char exe[MAX_PATH * 3];
    Vec<char> cmd = {};
    cmdline_arg(&cmd, test_fake_exe("ade-fake-mcp.exe", exe, sizeof(exe)));
    if (args && *args) {
        buf_append(&cmd, " ", 1);
        buf_append(&cmd, args, (u32)strlen(args));
    }
    McpClientOpts o = {};
    o.cmdline = cmd.data;
    o.env = env;
    o.env_count = env_count;
    o.cwd = cwd;
    o.start_timeout_ms = 15000;
    o.probe_timeout_ms = probe_ms;
    o.request_timeout_ms = 10000;
    if (e) o.events = McpClientEvents{ e, ev_changed, ev_closed };
    McpClient* c = mcp_client_start(&o, err, cap);
    vec_free(&cmd);
    return c;
}

bool has_tool(const McpToolList* l, const char* name) {
    for (u32 i = 0; i < l->tools.count; ++i)
        if (!strcmp(l->tools.data[i].name, name)) return true;
    return false;
}

bool call_text(McpClient* c, const char* tool, const char* args, McpToolResult* r, u32 timeout = 10000,
               const volatile bool* cancel = nullptr) {
    McpCallOpts o = { timeout, cancel };
    return mcp_client_call(c, tool, args, args ? (u32)strlen(args) : 0, &o, r);
}

}  // namespace

TEST(test_mcp_stdio_modern, "mcp: stdio dual-era server goes modern; paginated list; calls and results") {
    char err[512];
    McpClient* c = start_fake("", nullptr, err, sizeof(err));
    CHECKF(c != nullptr, "start: %s", err);
    if (!c) return;
    McpClientInfo info;
    mcp_client_info(c, &info);
    CHECK(info.era == MCP_ERA_MODERN && !strcmp(info.version, "2026-07-28") && !strcmp(info.server_name, "fake-mcp"));
    CHECK(info.alive && info.tools_list_changed && info.pid);

    McpToolList l;
    CHECKF(mcp_client_list_tools(c, &l, err, sizeof(err)), "list: %s", err);
    CHECKF(l.tools.count == 11, "tools %u", l.tools.count);     // pages of 3
    CHECK(has_tool(&l, "echo") && has_tool(&l, "slow") && !has_tool(&l, "extra"));
    for (u32 i = 0; i < l.tools.count; ++i) {
        const McpToolInfo* t = &l.tools.data[i];
        CHECK(t->schema.count && !strchr(t->schema.data, '\n') && t->schema.data[0] == '{');
        if (!strcmp(t->name, "echo")) {
            CHECKF(!strcmp(t->schema.data, "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"}}}"), "%s", t->schema.data);
            CHECK(!strcmp(t->description.data, "The echo tool"));
        }
    }
    mcp_tool_list_free(&l);

    McpToolResult r;
    CHECK(call_text(c, "echo", "{\"text\":\"h\\u00e9llo\"}", &r) && !r.is_error && !strcmp(r.text.data, "h\xC3\xA9llo"));
    mcp_result_free(&r);
    CHECK(call_text(c, "add", "{\"a\":2,\"b\":3.5}", &r) && !strcmp(r.text.data, "5.5"));
    mcp_result_free(&r);
    CHECK(call_text(c, "image", nullptr, &r) && r.image_count == 1 && !strcmp(r.images[0].mime, "image/png"));
    CHECK(r.image_count && r.images[0].b64.count > 20 && !strcmp(r.text.data, "a pixel"));
    mcp_result_free(&r);
    CHECK(call_text(c, "fail", "{}", &r) && r.is_error && !strcmp(r.text.data, "it failed"));
    mcp_result_free(&r);
    CHECK(!call_text(c, "rpc_error", "{}", &r) && r.is_error && strstr(r.text.data, "boom"));
    mcp_result_free(&r);
    CHECK(call_text(c, "resource", "{}", &r) && !r.is_error);
    CHECKF(strstr(r.text.data, "[resource file:///x.txt]\ninside") && strstr(r.text.data, "[resource link: y.bin <file:///y.bin>]") &&
               strstr(r.text.data, "[audio audio/wav"), "%s", r.text.data);
    mcp_result_free(&r);
    CHECK(!call_text(c, "echo", "[1,2]", &r) && r.is_error);
    mcp_result_free(&r);
    CHECK(!call_text(c, "nope", "{}", &r) && strstr(r.text.data, "Unknown tool"));
    mcp_result_free(&r);
    CHECK(mcp_client_ping(c, 5000));
    mcp_client_close(c);
}

TEST(test_mcp_stdio_legacy, "mcp: stdio legacy server (initialize handshake), silent probe, modern-only server") {
    char err[512];
    McpClient* c = start_fake("--era legacy", nullptr, err, sizeof(err));
    CHECKF(c != nullptr, "start: %s", err);
    if (c) {
        McpClientInfo info;
        mcp_client_info(c, &info);
        CHECK(info.era == MCP_ERA_LEGACY && !strcmp(info.version, "2025-06-18"));
        McpToolList l;
        CHECK(mcp_client_list_tools(c, &l, err, sizeof(err)) && l.tools.count == 11);
        mcp_tool_list_free(&l);
        McpToolResult r;
        CHECK(call_text(c, "echo", "{\"text\":\"x\"}", &r) && !strcmp(r.text.data, "x"));
        mcp_result_free(&r);
        CHECK(mcp_client_ping(c, 5000));
        mcp_client_close(c);
    }
    // A legacy server that ignores the probe: falls back after probe_timeout.
    const u64 t0 = GetTickCount64();
    c = start_fake("--era legacy --silent-probe", nullptr, err, sizeof(err), 300);
    CHECKF(c != nullptr, "start: %s", err);
    CHECKF(GetTickCount64() - t0 < 5000, "took %llu ms", (unsigned long long)(GetTickCount64() - t0));
    if (c) {
        McpClientInfo info;
        mcp_client_info(c, &info);
        CHECK(info.era == MCP_ERA_LEGACY);
        mcp_client_close(c);
    }
    c = start_fake("--era modern", nullptr, err, sizeof(err));
    CHECKF(c != nullptr, "start: %s", err);
    if (c) {
        McpClientInfo info;
        mcp_client_info(c, &info);
        CHECK(info.era == MCP_ERA_MODERN);
        McpToolResult r;
        CHECK(call_text(c, "add", "{\"a\":1,\"b\":1}", &r) && !strcmp(r.text.data, "2"));
        mcp_result_free(&r);
        mcp_client_close(c);
    }
}

namespace {
struct CancelArg {
    volatile bool* flag;
    u32 after;
};
DWORD WINAPI set_later(void* p) {
    CancelArg* a = (CancelArg*)p;
    Sleep(a->after);
    *a->flag = true;
    return 0;
}
}  // namespace

TEST(test_mcp_stdio_cancel_timeout, "mcp: stdio cancel and timeout (notifications/cancelled)") {
    char err[512];
    static const char* const k_eras[] = { "", "--era legacy" };
    for (const char* era : k_eras) {
        McpClient* c = start_fake(era, nullptr, err, sizeof(err));
        CHECKF(c != nullptr, "start: %s", err);
        if (!c) continue;
        volatile bool cancel = false;
        CancelArg a = { &cancel, 150 };
        HANDLE t = CreateThread(nullptr, 0, set_later, &a, 0, nullptr);
        const u64 t0 = GetTickCount64();
        McpToolResult r;
        CHECK(!call_text(c, "slow", "{\"ms\":5000}", &r, 10000, &cancel) && r.is_error && strstr(r.text.data, "cancelled"));
        CHECK(GetTickCount64() - t0 < 3000);
        mcp_result_free(&r);
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
        CHECK(!call_text(c, "slow", "{\"ms\":5000}", &r, 300) && strstr(r.text.data, "timed out"));
        mcp_result_free(&r);
        // The server saw both cancellations (stderr) and the connection still works.
        Vec<char> log = {};
        for (u32 i = 0; i < 100; ++i) {
            log.count = 0;
            mcp_client_stderr(c, &log);
            const char* first = strstr(log.data, "slow cancelled");
            if (first && strstr(first + 1, "slow cancelled")) break;
            Sleep(20);
        }
        const char* first = strstr(log.data, "slow cancelled");
        CHECKF(first && strstr(first + 1, "slow cancelled"), "stderr: %s", log.data);
        CHECK(strstr(log.data, "fake-mcp started") != nullptr);
        vec_free(&log);
        CHECK(call_text(c, "echo", "{\"text\":\"still\"}", &r) && !strcmp(r.text.data, "still"));
        mcp_result_free(&r);
        mcp_client_close(c);
    }
}

TEST(test_mcp_stdio_list_changed, "mcp: stdio list_changed (modern subscription and legacy notification)") {
    char err[512];
    static const char* const k_eras[] = { "", "--era legacy" };
    for (const char* era : k_eras) {
        Events e;
        events_init(&e);
        McpClient* c = start_fake(era, &e, err, sizeof(err));
        CHECKF(c != nullptr, "start: %s", err);
        if (c) {
            McpToolResult r;
            CHECK(call_text(c, "grow", "{}", &r) && !strcmp(r.text.data, "grown"));
            mcp_result_free(&r);
            CHECKF(WaitForSingleObject(e.changed, 5000) == WAIT_OBJECT_0, "no list_changed (%s)", era);
            McpToolList l;
            CHECK(mcp_client_list_tools(c, &l, err, sizeof(err)) && l.tools.count == 12 && has_tool(&l, "extra"));
            mcp_tool_list_free(&l);
            mcp_client_close(c);
        }
        events_free(&e);
    }
}

TEST(test_mcp_stdio_crash, "mcp: stdio server crash → closed, calls fail, stderr kept") {
    char err[512];
    Events e;
    events_init(&e);
    McpClient* c = start_fake("--era legacy", &e, err, sizeof(err));
    CHECKF(c != nullptr, "start: %s", err);
    if (c) {
        McpToolResult r;
        CHECK(!call_text(c, "crash", "{}", &r) && r.is_error);
        mcp_result_free(&r);
        CHECK(WaitForSingleObject(e.closed, 5000) == WAIT_OBJECT_0);
        CHECKF(strstr(e.why, "exited (code 3)"), "why: %s", e.why);
        McpClientInfo info;
        mcp_client_info(c, &info);
        CHECK(!info.alive);
        Vec<char> log = {};
        mcp_client_stderr(c, &log);
        CHECK(strstr(log.data, "fatal: crashing on request") != nullptr);
        vec_free(&log);
        const u64 t0 = GetTickCount64();
        CHECK(!call_text(c, "echo", "{}", &r) && strstr(r.text.data, "unavailable"));
        CHECK(GetTickCount64() - t0 < 1000);
        mcp_result_free(&r);
        mcp_client_close(c);
    }
    events_free(&e);
    // A command that doesn't exist fails to start with a message.
    McpClientOpts o = {};
    o.cmdline = "ade-no-such-program-xyz.exe";
    CHECK(mcp_client_start(&o, err, sizeof(err)) == nullptr && strstr(err, "can't start"));
    o = {};
    CHECK(mcp_client_start(&o, err, sizeof(err)) == nullptr && err[0]);
}

TEST(test_mcp_stdio_env_cwd, "mcp: stdio env and working directory") {
    char err[512], dir[MAX_PATH * 3];
    test_temp_path8("mcp-cwd", dir, sizeof(dir));
    wchar_t wdir[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, MAX_PATH);
    CreateDirectoryW(wdir, nullptr);
    const char* env[] = { "ADE_FAKE_VALUE=forty two" };
    McpClient* c = start_fake("", nullptr, err, sizeof(err), 0, env, 1, dir);
    CHECKF(c != nullptr, "start: %s", err);
    if (!c) return;
    McpToolResult r;
    CHECK(call_text(c, "env", "{\"name\":\"ADE_FAKE_VALUE\"}", &r) && !strcmp(r.text.data, "forty two"));
    mcp_result_free(&r);
    CHECK(call_text(c, "cwd", "{}", &r) && !_stricmp(r.text.data, dir));
    mcp_result_free(&r);
    mcp_client_close(c);
}
