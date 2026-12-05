// The "ade" MCP server: tool tables from every module assembled into one core, registered with the hub and served
// on a named pipe for harness agents (see ade_mcp.h).
#include "app/ade_mcp.h"
#include "agent/harness.h"
#include "app/cef_browser.h"
#include "app/panel.h"
#include "zc/str.h"
#include "mcp/bridge.h"
#include "mcp/hub.h"
#include "zc/mcp_server.h"
#include <atomic>
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 TOOLS_MAX = 64;
}  // namespace

static AdeToolsReg* s_regs;
static McpToolDef s_tools[TOOLS_MAX], s_native_tools[TOOLS_MAX];
static char s_instructions[4096];
static McpServerCore s_core, s_native_core;     // every tool (harness pipe) / without the harness-only ones (hub)
static bool s_registered;
static std::atomic<bool> s_stop{ false };
static char s_pipe[160];
static McpPipeHost* s_host;

void ade_mcp_register(AdeToolsReg* r) {
    r->next = s_regs;
    s_regs = r;
}

const char* ade_mcp_pipe_name() { return s_pipe; }
const McpServerCore* ade_mcp_core() { return s_registered ? &s_core : nullptr; }
bool ade_mcp_stopping() { return s_stop.load(); }

void bm_dev_start();        // browser_mcp_dev.cpp: ADE_BROWSER_MCP_SCRIPT runner

static void assemble(bool browser) {
    u32 n = 0, nn = 0;
    s_instructions[0] = 0;
    str_copy(s_instructions, sizeof(s_instructions), "Tools of the Overseer desktop app.");
    for (const AdeToolsReg* r = s_regs; r; r = r->next) {
        if ((r->flags & ADE_TOOLS_BROWSER) && !browser) continue;
        for (u32 i = 0; i < r->count && n < TOOLS_MAX; ++i) {
            s_tools[n++] = r->tools[i];
            if (!(r->flags & ADE_TOOLS_HARNESS_ONLY)) s_native_tools[nn++] = r->tools[i];
        }
        if (r->instructions) {
            const u32 len = (u32)strlen(s_instructions);
            snprintf(s_instructions + len, sizeof(s_instructions) - len, " %s", r->instructions);
        }
    }
    s_core = { "ade", "0.2.0", s_instructions, s_tools, n, nullptr, nullptr, 0, ADE_MCP_CALLER_METHOD };
    s_native_core = s_core;
    s_native_core.tools = s_native_tools;
    s_native_core.tool_count = nn;
}

APP_HOOK(ade_mcp_frame, HOOK_FRAME) {
    if (s_registered || browser_state() == BROWSER_OFF) return;
    McpServerStatus st;
    assemble(browser_state() == BROWSER_READY);
    if (!mcp_hub_add_local("ade", &s_native_core) && !mcp_hub_find_status("ade", &st)) return;    // hub not up yet: next frame
    s_registered = true;
    s_host = ade_pipe_host_start(&s_core, s_pipe, sizeof(s_pipe));
    if (s_host) harness_set_local_mcp("ade", s_pipe);      // harness agents reach the tools via --mcp-bridge
    bm_dev_start();
}

APP_HOOK(ade_mcp_shutdown, HOOK_SHUTDOWN) {
    harness_set_local_mcp("ade", nullptr);
    s_stop.store(true);
    mcp_pipe_host_stop(s_host);
    s_host = nullptr;
    s_pipe[0] = 0;
}
