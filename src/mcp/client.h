#pragma once
// MCP client over stdio (child process in a job object) or streamable HTTP. Dual-era (MCP versioning page):
// - modern (2026-07-28, stateless): every request carries _meta protocolVersion / clientInfo / clientCapabilities;
//   server/discover probes the server; tool list changes arrive on a subscriptions/listen stream.
// - legacy (2025-11-25 and earlier): initialize + notifications/initialized; HTTP sessions (Mcp-Session-Id, DELETE
//   on close) and the optional GET stream for server-initiated messages.
// stdio probes with server/discover and falls back to initialize on any non-modern error or no answer; HTTP tries
// server/discover and falls back on a 4xx without a modern error body. The deprecated 2024-11-05 HTTP+SSE transport
// is not supported.
//
// Threads: every function may be called from any thread except the event callbacks' threads (events run on the
// transport's reader / HTTP threads: schedule work elsewhere, never call the client from them).
#include "zc/mcp_result.h"

extern const char* const MCP_VERSION_MODERN;           // "2026-07-28"
extern const char* const MCP_VERSIONS_LEGACY[];        // newest first: "2025-11-25", ... "2024-11-05"
extern const u32 MCP_VERSIONS_LEGACY_COUNT;
extern const char* const MCP_CLIENT_NAME;              // "multi-acc-ade"
extern const char* const MCP_CLIENT_VERSION;

enum McpEra : u8 { MCP_ERA_UNKNOWN, MCP_ERA_MODERN, MCP_ERA_LEGACY };

struct McpClientEvents {
    void* user;
    void (*on_tools_changed)(void* user);           // notifications/tools/list_changed: refetch on another thread
    void (*on_closed)(void* user, const char* why); // the transport ended (process exited, stream broke)
};

struct McpClientOpts {
    // stdio: a command line (build it with cmdline_arg, agent/proc.h); HTTP: a url. Exactly one of the two.
    const char* cmdline;
    const char* cwd;                    // stdio working directory (null = inherit)
    const char* const* env;             // stdio: extra "NAME=VALUE" entries
    u32 env_count;
    const char* url;
    const char* headers;                // HTTP: extra "Name: value\r\n" lines (auth); may be null
    const char* const* roots;           // absolute folders answered to roots/list (legacy servers); may be null
    u32 root_count;
    u32 start_timeout_ms;               // spawn / connect + handshake (0 = 60 s)
    u32 probe_timeout_ms;               // stdio: how long server/discover may stay unanswered (0 = 5 s)
    u32 request_timeout_ms;             // tools/list and other requests (0 = 60 s)
    const volatile bool* cancel;        // polled during mcp_client_start (stop while starting); may be null
    McpClientEvents events;
};

struct McpToolInfo {
    char name[128];
    char title[128];
    Vec<char> description;              // NUL-terminated ("" when none)
    Vec<char> schema;                   // inputSchema, compact JSON object, NUL-terminated
    bool read_only;                     // annotations.readOnlyHint (the server's own claim: a hint, not a guarantee)
};
struct McpToolList {
    Vec<McpToolInfo> tools;             // server order
};
void mcp_tool_list_free(McpToolList* l);

struct McpCallOpts {
    u32 timeout_ms;                     // 0 = 120 s
    const volatile bool* cancel;        // polled; may be null
};

struct McpClientInfo {
    u8 era;                             // McpEra
    char version[16];                   // protocol version in use
    char server_name[128];
    char server_version[64];
    bool tools_list_changed;            // the server announces tool list changes
    bool alive;
    u32 pid;                            // stdio: server process id
};

struct McpClient;

// Starts the server / connects and runs the handshake (blocking, bounded by start_timeout_ms). Null with a message
// on failure. The returned client holds one reference.
McpClient* mcp_client_start(const McpClientOpts* o, char* err, u32 cap);
// Stops the transport (idempotent; in-flight calls fail) and drops the caller's reference.
void mcp_client_close(McpClient* c);
// mcp_client_close for each (nulls skipped), side by side: every stdio server's grace to exit runs in parallel.
void mcp_clients_close(McpClient* const* list, u32 n);
void mcp_client_addref(McpClient* c);
void mcp_client_release(McpClient* c);              // the last release frees the memory

// Every page of tools/list (bounded: 2000 tools, 100 pages).
bool mcp_client_list_tools(McpClient* c, McpToolList* out, char* err, u32 cap);
// tools/call. `args_json` must be a JSON object (null / empty = {}). True when the server returned a result (which may
// itself be an error: out->is_error); false on timeout / cancel / protocol / transport failure (out->text says why,
// is_error set). `out` is always filled; free it with mcp_result_free.
bool mcp_client_call(McpClient* c, const char* tool, const char* args_json, u32 args_len, const McpCallOpts* o,
                     McpToolResult* out);
// Liveness check: ping (legacy) / server/discover (modern).
bool mcp_client_ping(McpClient* c, u32 timeout_ms);
void mcp_client_info(McpClient* c, McpClientInfo* out);
// The server's stderr (stdio), last 64 KiB, appended to `out` (NUL-terminated).
void mcp_client_stderr(McpClient* c, Vec<char>* out);
