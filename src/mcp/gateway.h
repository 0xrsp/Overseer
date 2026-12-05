#pragma once
// MCP gateway (DESIGN.md §9): a stdio MCP server with a large tool list (Peregrine: 129 tools, ~100 KB of schemas)
// served through a few small tools, so a session doesn't carry every schema in every request. The commands are sorted
// into classes by what they may change; the gateway has one tool per class (permission rules and prompts work per
// tool name) plus `help`, which lists the commands and returns the schemas the model asks for.
//
// Child servers start on first use, one per caller (the calling session's token, mcp_call_ctx), since a server like
// Peregrine keeps per-connection state (the open program, emulator sessions, undo). Idle children are closed by
// gateway_reap; when all slots are taken the least recently used idle child is closed. When a caller's child died or
// was closed under it, its next call starts a new one and that result says the state is gone. Closing a child closes
// its stdin first (Peregrine saves its database then).
//
// Threads: every function except create / destroy may be called from any thread.
#include "mcp/client.h"
#include "zc/mcp_server.h"

// Ordered by what a command may change: a gateway tool of class k runs commands of class <= k.
enum GwClass : u8 { GW_QUERY, GW_EDIT, GW_EXPORT, GW_CLASS_COUNT };

// Class of one command. `read_only`: the server's readOnlyHint; `args` / `obj`: the call's arguments (null when
// classifying for the help index).
typedef u8 (*GwClassifyFn)(const char* tool, bool read_only, const JsonDoc* args, u32 obj);

constexpr u32 GW_CHILD_MAX = 8;

struct GatewayConf {
    const char* label;                          // "Peregrine" (messages)
    const char* cmdline;                        // child server command line (copied)
    const char* env;                            // extra environment: "NAME=VALUE" lines, '\n'-separated (copied; may be null)
    const char* tool_names[GW_CLASS_COUNT];     // the gateway's tool per class ("query", ...); static strings
    const char* class_titles[GW_CLASS_COUNT];   // help index headings; static strings
    GwClassifyFn classify;
    u32 max_children;                           // 0 = 4 (≤ GW_CHILD_MAX)
    u32 idle_ms;                                // 0 = 15 min
    u32 call_timeout_ms;                        // 0 = 10 min
    u32 start_timeout_ms;                       // 0 = 30 s
};

struct Gateway;

Gateway* gateway_create(const GatewayConf* conf);
void gateway_destroy(Gateway* g);               // closes every child (safe on null)
u32 gateway_reap(Gateway* g, u64 now_ms);       // closes children idle since before now - idle_ms; returns how many
u32 gateway_child_count(Gateway* g);
u64 gateway_now_ms();                           // the clock gateway_reap compares with (GetTickCount64)

// Tool bodies. `caller`: the session token ("" = one shared child for unknown callers).
// help {tools?: string | string[]}: the command index by class, or the description + input schema of each named one.
void gateway_help(Gateway* g, const char* caller, const JsonDoc* a, u32 obj, McpToolResult* out);
// {tool: string, args?: object}: runs `tool` on the caller's child when its class is at most `cls`; otherwise an error
// result naming the gateway tool to use.
void gateway_call(Gateway* g, u8 cls, const char* caller, const JsonDoc* a, u32 obj, const volatile bool* cancel,
                  McpToolResult* out);
