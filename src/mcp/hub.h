#pragma once
// MCP hub: the app's MCP servers (Config.mcp[] over stdio / HTTP, plus in-process servers) and their tools under
// provider-safe names "mcp__<server>__<tool>". One process-wide hub.
//
// Threads: every function may be called from any thread (UI, agent workers); mcp_hub_call blocks the caller only.
// Each running configured server has a worker thread (start, tool list, refetch on list_changed). The change
// listener runs on hub / transport threads: post a wake-up to the UI, don't call back into the hub from it.
#include "config/config.h"
#include "llm/provider.h"
#include "zc/mcp_result.h"

struct McpServerCore;

constexpr u32 MCP_HUB_MAX_SERVERS = CONFIG_MCP_MAX + 16;     // configured + in-process

enum McpStatus : u8 { MCP_STOPPED, MCP_STARTING, MCP_READY, MCP_FAILED };

struct McpServerStatus {
    char name[64];
    u8 status;                  // McpStatus
    bool local;                 // in-process server
    bool enabled;               // configured servers: Enabled in the ini
    u32 tool_count;
    char message[512];          // FAILED: why (with the last stderr line); READY: server name / version / protocol
    char protocol[16];          // MCP version in use ("" until ready)
};

// Immutable list of every ready server's tools, sorted by name (stable request prefix). Valid until released.
struct McpHubTool {
    const char* name;           // "mcp__<server>__<tool>" (≤ 64 chars, [A-Za-z0-9_-])
    const char* description;
    const char* schema;         // inputSchema JSON object
    const char* server;         // server name
    const char* tool;           // the tool's own name on its server
    u32 hints;                  // McpToolHints of in-process servers (ours, trusted); 0 for configured servers
};
struct McpToolSnapshot {
    const McpHubTool* tools;
    const ToolSpec* specs;      // same order: {name, description, schema} for llm/provider.h requests
    u32 count;
    u32 version;                // mcp_hub_version() when it was built
};

// `roots`: absolute project folders offered to legacy servers through roots/list (copied).
void mcp_hub_init(const char* const* roots, u32 root_count);
void mcp_hub_shutdown();        // stops every server, drops the tables (snapshots still held stay valid)

// Applies the configured server set: unknown names are added, missing ones stopped and removed, changed ones
// restarted when running. With `autostart`, enabled servers that aren't running are started. `cwd`: stdio working
// directory (the project folder; may be null).
void mcp_hub_configure(const McpServerConf* confs, u32 count, const char* cwd, bool autostart);
// Registers an in-process server (wave 3: browser, ade). Ready at once; the core must outlive the hub.
bool mcp_hub_add_local(const char* name, const McpServerCore* core);
// Removes a registered in-process server, rebuilds the tool snapshot and notifies listeners.
// False when the hub isn't ready or no in-process server with that name is registered.
bool mcp_hub_remove_local(const char* name);

bool mcp_hub_start(const char* name);      // async: STARTING now, READY / FAILED later
bool mcp_hub_stop(const char* name);       // blocks until the server's worker ended
bool mcp_hub_restart(const char* name);

u32 mcp_hub_server_count();
bool mcp_hub_server_status(u32 i, McpServerStatus* out);
bool mcp_hub_find_status(const char* name, McpServerStatus* out);
// The server's stderr (last 64 KiB) appended to `out`. False when unknown / not a stdio server.
bool mcp_hub_stderr(const char* name, Vec<char>* out);
// Bumps on every status or tool list change.
u32 mcp_hub_version();
void mcp_hub_set_listener(void (*fn)(void* user), void* user);

McpToolSnapshot* mcp_hub_tools();                  // current snapshot, referenced (never null after init)
void mcp_hub_tools_release(McpToolSnapshot* s);

inline bool mcp_hub_is_tool(const char* name) { return name && name[0] == 'm' && name[1] == 'c' && name[2] == 'p' && name[3] == '_' && name[4] == '_'; }
// Calls a namespaced tool. timeout_ms 0 = 120 s; `cancel` polled. True when the server produced a result (which may
// be an error result); false when the tool is unknown, the server isn't ready or the call failed. `out` is always
// filled (free with mcp_result_free).
bool mcp_hub_call(const char* name, const char* args_json, u32 args_len, McpToolResult* out,
                  const volatile bool* cancel = nullptr, u32 timeout_ms = 0);

// Namespaced tool name for (server, tool): sanitized to [A-Za-z0-9_-], ≤ 64 chars (a hash suffix keeps long names
// unique). Exposed for tests.
void mcp_hub_tool_name(const char* server, const char* tool, char* out, u32 cap);
