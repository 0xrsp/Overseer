// The "peregrine" MCP server in the app (mcp/peregrine.h): registered with the hub once it is up (native sessions see
// mcp__peregrine__*), served on a named pipe for harness agents like the ade server, idle peregrine-cli children
// closed every half minute. Nothing is registered when peregrine-cli isn't there (BUNDLE_TOOLS=OFF, no ADE_PEREGRINE).
#include "agent/harness.h"
#include "zc/proc.h"
#include "app/panel.h"
#include "app/tool_status.h"
#include "mcp/bridge.h"
#include "mcp/hub.h"
#include "mcp/peregrine.h"
#include "zc/mcp_server.h"
#include "project/paths.h"

namespace {
constexpr u64 REAP_EVERY_MS = 30 * 1000;
}  // namespace

static PeregrineMcp s_pg;
static bool s_tried, s_registered;
static McpPipeHost* s_host;
static char s_pipe[160];
static u64 s_next_reap;

static bool pg_create() {
    char bin[1024], cli[1024];
    if (!tool_bundled_bin_dir(bin, sizeof(bin))) bin[0] = 0;
    if (!peregrine_find_cli(bin, cli, sizeof(cli))) return false;
    // Scratch runs (--data-dir) keep Peregrine's databases there too; normal runs share them with Peregrine's GUI.
    char data[1024] = "";
    if (paths_scratch() && !path_join(data, sizeof(data), paths_data_dir(), "peregrine")) return false;
    Vec<char> cmd = {};
    cmdline_arg(&cmd, cli);
    cmdline_arg(&cmd, "mcp");
    const bool ok = cmd.data && peregrine_mcp_init(&s_pg, cmd.data, data, nullptr);
    vec_free(&cmd);
    return ok;
}

APP_HOOK(peregrine_mcp_frame, HOOK_FRAME) {
    if (s_registered) {
        const u64 now = gateway_now_ms();
        if (now >= s_next_reap) {
            s_next_reap = now + REAP_EVERY_MS;
            gateway_reap(s_pg.gw, now);
        }
        return;
    }
    if (!s_tried) {
        s_tried = true;
        if (!pg_create()) return;
    }
    if (!s_pg.gw) return;
    McpServerStatus st;
    if (!mcp_hub_add_local("peregrine", &s_pg.core) && !mcp_hub_find_status("peregrine", &st)) return;   // hub not up yet
    s_registered = true;
    s_host = ade_pipe_host_start(&s_pg.core, s_pipe, sizeof(s_pipe));
    if (s_host) harness_set_local_mcp("peregrine", s_pipe);
}

APP_HOOK(peregrine_mcp_shutdown, HOOK_SHUTDOWN) {
    harness_set_local_mcp("peregrine", nullptr);
    mcp_pipe_host_stop(s_host);
    s_host = nullptr;
    s_pipe[0] = 0;
    // Idle children get a clean stdin close now (Peregrine saves its database then); the hub keeps a pointer to the
    // core until it shuts down, so the gateway itself stays until exit.
    gateway_reap(s_pg.gw, ~0ull);
}
