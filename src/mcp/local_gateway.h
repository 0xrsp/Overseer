#pragma once
// In-process MCP gateway (no child processes): serves a flat table of McpToolDef commands through a small set of
// tier-dispatched tools (e.g. query / browser / act) plus `help`, so sessions don't carry dozens of schemas in every
// request. Optional pass-through top-level tools (e.g. ask_user on harness pipes) are included on `full_core` while
// omitted from `native_core`.
//
// Threads: immutable once initialized; help, dispatch and lookup are lock-free and safe from any thread.
#include "zc/mcp_server.h"

constexpr u32 LGW_TIER_MAX = 4;
constexpr u32 LGW_CMD_MAX = 128;
constexpr u32 LGW_PASSTHROUGH_MAX = 8;
constexpr u32 LGW_EXPOSED_MAX = 1 + LGW_TIER_MAX + LGW_PASSTHROUGH_MAX;

// Ordered tiers: a gateway tool at tier k runs commands whose required tier is <= k.
enum LocalGwTier : u8 {
    LGW_QUERY = 0,
    LGW_BROWSER = 1,
    LGW_ACT = 2,
};

// Required tier (0 .. tier_count-1) for one command. `args` / `obj` are the call's argument object (null / 0 when
// classifying for the help index or schema lookup).
typedef u8 (*LocalGwClassifyFn)(const McpToolDef* cmd, u32 cmd_flags, const JsonDoc* args, u32 obj);

// Optional formatter for argument schemas in `help {tools: [...]}` (e.g. TOON when smaller).
// Returns true and appends formatted text to `out`; false falls back to the raw JSON schema.
typedef bool (*LocalGwFormatSchemaFn)(const char* json, u32 len, Vec<char>* out);

struct LocalGatewayCmd {
    McpToolDef def;
    u32 flags;                          // caller-defined flags passed to classify (e.g. AdeToolsFlags)
    void* user;                         // passed to def.fn (falls back to conf.cmd_user when null)
};

struct LocalGatewayTier {
    const char* name;                   // exposed tool name ("query", "browser", "act"); static string
    const char* description;            // exposed tool description; static string
    const char* title;                  // help index heading; static string
    const char* schema;                 // call inputSchema JSON (null = built-in default)
    u32 hints;                          // McpToolHints (e.g. MCP_TOOL_READONLY for query)
    bool omit_if_empty;                 // omit from exposed tools and help index when no command classifies here
};

struct LocalGatewayConf {
    const char* server_name;            // e.g. "ade"
    const char* server_version;         // e.g. "0.3.0"
    const char* label;                  // display name in help / error messages
    const char* instructions;           // server instructions (may be null)
    const char* help_desc;              // description for `help` (null = built-in default)
    const char* help_schema;            // inputSchema for `help` (null = built-in default)
    const char* caller_method;          // McpServerCore::caller_method (may be null)
    LocalGatewayTier tiers[LGW_TIER_MAX];
    u32 tier_count;                     // 1..LGW_TIER_MAX
    LocalGwClassifyFn classify;
    LocalGwFormatSchemaFn format_schema; // optional (may be null)
    void* cmd_user;                     // default user pointer for commands when cmd.user == null
};

struct LocalGateway {
    LocalGatewayConf conf;
    LocalGatewayCmd cmds[LGW_CMD_MAX];
    u32 cmd_count;
    LocalGatewayCmd passthrough[LGW_PASSTHROUGH_MAX];
    u32 passthrough_count;
    bool tier_active[LGW_TIER_MAX];
    McpToolDef native_tools[LGW_EXPOSED_MAX];   // help + active tiers
    u32 native_tool_count;
    McpToolDef full_tools[LGW_EXPOSED_MAX];     // help + active tiers + passthrough
    u32 full_tool_count;
    McpServerCore native_core;                  // user = this, tools = native_tools
    McpServerCore full_core;                    // user = this, tools = full_tools
};

// Initializes `g` from `conf`, `cmds`, and optional `passthrough` top-level tools (exposed on `full_core` only).
// `g` must stay at the same address while `native_core` / `full_core` are in use.
bool local_gateway_init(LocalGateway* g, const LocalGatewayConf* conf,
                        const LocalGatewayCmd* cmds, u32 cmd_count,
                        const LocalGatewayCmd* passthrough = nullptr, u32 passthrough_count = 0);

// Finds a registered command by exact name (null when unknown). Does not search pass-through tools.
const LocalGatewayCmd* local_gateway_find(const LocalGateway* g, const char* name);

// Tool bodies (also callable directly in tests).
void local_gateway_help(const LocalGateway* g, const JsonDoc* a, u32 obj, McpToolResult* out);
void local_gateway_call(const LocalGateway* g, u8 tier, const JsonDoc* a, u32 obj, McpToolResult* out);
