// The "peregrine" MCP server in the app (mcp/peregrine.h): opt-in via g_config.peregrine (or ADE_PEREGRINE env
// override). Registered with the hub once enabled (native sessions see mcp__peregrine__*), served on a named pipe
// for harness agents like the ade server, idle peregrine-cli children closed every half minute. Toggling
// g_config.peregrine registers / unregisters live on the next frame. Nothing is registered when peregrine-cli isn't
// there (BUNDLE_TOOLS=OFF, no ADE_PEREGRINE).
#include "agent/harness.h"
#include "app/ade_mcp.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/tool_status.h"
#include "mcp/bridge.h"
#include "mcp/hub.h"
#include "mcp/peregrine.h"
#include "project/paths.h"
#include "zc/mcp_server.h"
#include "zc/proc.h"
#include <windows.h>
#include <atomic>

namespace {
constexpr u64 REAP_EVERY_MS = 30 * 1000;
}  // namespace

static PeregrineMcp s_pg;
static bool s_tried, s_registered;
static McpPipeHost* s_host;
static char s_pipe[160];
static u64 s_next_reap;
static std::atomic<bool> s_reaping;     // a periodic reap is running on the thread pool

// Closing a child waits up to 1.5 s for it to save and exit (gateway.h): never on the UI thread. The gateway is
// thread-safe and stays alive until exit. ctx non-null: every idle child, else those idle for the gateway's idle_ms.
static void CALLBACK reap_work(PTP_CALLBACK_INSTANCE, void* all) {
    gateway_reap(s_pg.gw, all ? ~0ull : gateway_now_ms());
    if (!all) s_reaping.store(false);
}

static void reap_async(bool all) {
    if (!all && s_reaping.exchange(true)) return;
    if (TrySubmitThreadpoolCallback(reap_work, all ? (void*)1 : nullptr, nullptr)) return;
    if (!all) s_reaping.store(false);
}

bool peregrine_mcp_active() { return s_registered; }

static bool pg_env_override() {
    static bool checked = false, set = false;
    if (!checked) {
        checked = true;
        wchar_t env[16];
        const DWORD n = GetEnvironmentVariableW(L"ADE_PEREGRINE", env, (DWORD)ARRAY_COUNT(env));
        set = n > 0 && (n >= (DWORD)ARRAY_COUNT(env) || env[0] != 0);
    }
    return set;
}

static bool pg_wanted() { return g_config.peregrine || pg_env_override(); }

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

static void pg_unregister() {
    harness_set_local_mcp("peregrine", nullptr);
    mcp_hub_remove_local("peregrine");
    mcp_pipe_host_stop(s_host);
    s_host = nullptr;
    s_pipe[0] = 0;
    s_registered = false;
    // Reap idle children cleanly; s_pg itself stays alive so any in-flight hub call finishes safely.
    if (s_pg.gw) reap_async(true);
}

void peregrine_mcp_sync() {
    if (!pg_wanted()) {
        if (s_registered) pg_unregister();
        return;
    }
    if (s_registered) {
        const u64 now = gateway_now_ms();
        if (now >= s_next_reap) {
            s_next_reap = now + REAP_EVERY_MS;
            reap_async(false);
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
    s_next_reap = gateway_now_ms() + REAP_EVERY_MS;
    s_host = ade_pipe_host_start(&s_pg.core, s_pipe, sizeof(s_pipe));
    if (s_host) harness_set_local_mcp("peregrine", s_pipe);
}

APP_HOOK(peregrine_mcp_frame, HOOK_FRAME) {
    peregrine_mcp_sync();
}

static void exit_reap(void*) { gateway_reap(s_pg.gw, ~0ull); }

APP_HOOK(peregrine_mcp_shutdown, HOOK_SHUTDOWN) {
    harness_set_local_mcp("peregrine", nullptr);
    mcp_pipe_host_stop(s_host);
    s_host = nullptr;
    s_pipe[0] = 0;
    s_registered = false;
    // Idle children get a clean stdin close now (Peregrine saves its database then); the hub keeps a pointer to the
    // core until it shuts down, so the gateway itself stays until exit.
    if (s_pg.gw) app_exit_work(exit_reap, nullptr);
}
