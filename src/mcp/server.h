#pragma once
// MCP server core, transport-neutral: JSON-RPC handling of server/discover, initialize, ping, tools/list and
// tools/call over a static tool table. Used in-process by the hub (mcp_hub_add_local), over the GUI's named pipe
// (mcp/pipe_host.h) and through `ade.exe --mcp-bridge` by harnesses. Dual-era like the client: requests with
// _meta protocolVersion are served statelessly (2026-07-28); initialize selects legacy semantics per connection.
// Adapted from peregrine's src/mcp/mcp.cpp (envelope, batch handling, initialize).
//
//     static void run_notify(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) { ... }
//     static const McpToolDef s_tools[] = { { "notify", "Shows a notification", R"({"type":"object",...})", run_notify, 0 } };
//     static const McpServerCore s_ade = { "ade", "0.1.0", "Tools of the multi-acc-ade GUI.", s_tools, 1, nullptr };
#include "mcp/result.h"

// Tool function: arguments are a parsed JSON object (`obj`). Called on whatever thread serves the request (pipe
// client threads, agent workers through the hub) — tool functions must be thread-safe.
typedef void (*McpToolFn)(void* user, const JsonDoc* args, u32 obj, McpToolResult* out);

enum McpToolHints : u32 { MCP_TOOL_READONLY = 1, MCP_TOOL_DESTRUCTIVE = 2, MCP_TOOL_OPEN_WORLD = 4 };

struct McpToolDef {
    const char* name;
    const char* description;
    const char* input_schema_json;      // JSON Schema object (may be pretty-printed)
    McpToolFn fn;
    u32 hints;                          // McpToolHints → annotations
};

struct McpServerCore {
    const char* name;                   // serverInfo.name
    const char* version;
    const char* instructions;           // may be null
    const McpToolDef* tools;
    u32 tool_count;
    void* user;                         // passed to every tool function
};

// Per-connection state (the legacy handshake). Zero-initialize.
struct McpServerSession {
    char protocol[16];                  // negotiated legacy version ("" before initialize)
    char client[64];                    // clientInfo.name
    bool initialized;                   // initialize answered
    bool ready;                         // notifications/initialized received
};

extern const char* const MCP_SERVER_VERSIONS[];     // every version the core speaks, newest first
extern const u32 MCP_SERVER_VERSION_COUNT;

// Handles one message (object or batch) and appends the reply line ("...\n") to `out` (nothing for notifications).
// Malformed input gets a JSON-RPC error reply; never fails otherwise.
void mcp_server_handle(const McpServerCore* core, McpServerSession* s, const char* msg, u32 len, Vec<char>* out);
const McpToolDef* mcp_server_find(const McpServerCore* core, const char* name);
// Runs a tool directly with JSON arguments (in-process callers). False when the tool is unknown or the arguments
// aren't a JSON object (error result filled).
bool mcp_server_call(const McpServerCore* core, const char* name, const char* args_json, u32 len, McpToolResult* out);
