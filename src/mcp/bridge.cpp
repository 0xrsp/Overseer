// Pipe hosts and the stdio <-> named pipe relay for `ade.exe --mcp-bridge` (see bridge.h), on zc/pipe.h.
#include "mcp/bridge.h"
#include "zc/pipe.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

McpPipeHost* ade_pipe_host_start(const McpServerCore* core, char* name_out, u32 cap) {
    PipeServerConfig cfg = {};
    cfg.prefix = "multi-acc-ade-mcp-";
    cfg.line_flags = LINES_SKIP_BLANK;
    return mcp_pipe_host_start(core, &cfg, name_out, cap);
}

int mcp_bridge_relay(void* in, void* out, void* pipe_rd, void* pipe_wr, u32 flush_ms) {
    PipeBridgeOptions o = { "ade/flush", "ade-flush-", flush_ms };
    return pipe_bridge_relay(in, out, pipe_rd, pipe_wr, &o);
}

static void err_out(const char* msg) {
    DWORD put = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), msg, (DWORD)strlen(msg), &put, nullptr);
}

bool mcp_bridge_caller_line(int argc, wchar_t** argv, char* out, u32 cap) {
    if (cap) out[0] = 0;
    const wchar_t* tok = nullptr;
    for (int i = 0; i + 1 < argc; ++i)
        if (!wcscmp(argv[i], L"--mcp-caller")) tok = argv[i + 1];
    if (!tok) return true;
    char t[72];
    u32 n = 0;
    for (; tok[n] && n < sizeof(t) - 1; ++n) {
        if (tok[n] > 0x7F) return false;
        t[n] = (char)tok[n];
    }
    t[n] = 0;
    if (tok[n] || !mcp_caller_token_ok(t)) return false;
    const int k = snprintf(out, cap, "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":{\"token\":\"%s\"}}\n",
                           ADE_MCP_CALLER_METHOD, t);
    return k > 0 && (u32)k < cap;
}

int mcp_bridge_main(int argc, wchar_t** argv) {
    const wchar_t* name = nullptr;
    for (int i = 0; i + 1 < argc; ++i)
        if (!wcscmp(argv[i], L"--mcp-bridge")) name = argv[i + 1];
    char name8[300];
    if (!name || wcsncmp(name, L"\\\\.\\pipe\\", 9) || wcslen(name) > 256 || !utf8_from_wide(name8, sizeof(name8), name)) {
        err_out("ade: --mcp-bridge needs a pipe name (\\\\.\\pipe\\...)\n");
        return 1;
    }
    // Which app session this harness serves (the ade chat tools need to know their caller): one notification first.
    char line[160];
    if (!mcp_bridge_caller_line(argc, argv, line, sizeof(line))) {
        err_out("ade: --mcp-caller needs 1-64 lower-case hex digits\n");
        return 1;
    }
    char err[256] = "";
    u32 e = 0;
    void* pipe = pipe_connect(name8, 0, err, sizeof(err), &e);
    if (!pipe) {
        char msg[600];
        if (e == ERROR_INVALID_OWNER)
            snprintf(msg, sizeof(msg), "ade: refusing the MCP pipe: it isn't owned by the current user\n");
        else
            snprintf(msg, sizeof(msg), "ade: can't connect to %s (error %u): is the app running?\n", name8, e);
        err_out(msg);
        return 1;
    }
    if (line[0]) {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const bool ok = ev && pipe_write_all(pipe, line, (u32)strlen(line), ev);
        if (ev) CloseHandle(ev);
        if (!ok) {
            err_out("ade: the MCP pipe closed\n");
            CloseHandle(pipe);
            return 1;
        }
    }
    const int rc = mcp_bridge_relay(GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), pipe, pipe);
    CloseHandle(pipe);
    return rc;
}
