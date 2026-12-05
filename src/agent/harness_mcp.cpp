// In-process MCP servers offered to harness agents through `ade.exe --mcp-bridge <pipe>` (agent/harness.h).
#include "agent/harness_internal.h"
#include "zc/str.h"
#include <windows.h>
#include <string.h>

namespace {
constexpr u32 LOCAL_MCP_MAX = 4;
struct LocalMcp {
    char name[64];
    char pipe[256];
};
SRWLOCK s_lock = SRWLOCK_INIT;
LocalMcp s_local[LOCAL_MCP_MAX];
u32 s_count;
}  // namespace

void harness_set_local_mcp(const char* server_name, const char* pipe_name) {
    if (!server_name || !server_name[0]) return;
    AcquireSRWLockExclusive(&s_lock);
    u32 i = 0;
    while (i < s_count && strcmp(s_local[i].name, server_name)) ++i;
    if (!pipe_name || !pipe_name[0]) {
        if (i < s_count) {
            s_local[i] = s_local[s_count - 1];
            --s_count;
        }
    } else if (i < s_count || s_count < LOCAL_MCP_MAX) {
        if (i == s_count) ++s_count;
        str_copy(s_local[i].name, sizeof(s_local[i].name), server_name);
        str_copy(s_local[i].pipe, sizeof(s_local[i].pipe), pipe_name);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

u32 hmcp_servers(HarnessMcpRows* out, const char* caller) {
    memset(out, 0, sizeof(*out));
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);     // the bootstrap ade.exe in release layouts
    if (!n || n >= MAX_PATH || !utf8_from_wide_trunc(out->exe, sizeof(out->exe), exe)) return 0;
    if (caller) str_copy(out->caller, sizeof(out->caller), caller);
    AcquireSRWLockShared(&s_lock);
    for (u32 i = 0; i < s_count && out->count < HARNESS_LOCAL_MCP_MAX; ++i) {
        const u32 k = out->count++;
        str_copy(out->names[k], sizeof(out->names[k]), s_local[i].name);
        str_copy(out->pipes[k], sizeof(out->pipes[k]), s_local[i].pipe);
        out->args[k][0] = "--mcp-bridge";
        out->args[k][1] = out->pipes[k];
        AcpMcpServer* m = &out->rows[k];
        m->name = out->names[k];
        m->command = out->exe;
        m->args = out->args[k];
        m->arg_count = 2;
        if (out->caller[0]) {
            out->args[k][2] = "--mcp-caller";
            out->args[k][3] = out->caller;
            m->arg_count = 4;
        }
    }
    ReleaseSRWLockShared(&s_lock);
    return out->count;
}
