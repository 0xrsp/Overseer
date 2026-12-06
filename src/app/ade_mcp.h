#pragma once
// The app's own MCP server "ade" (DESIGN.md §8, §9): every in-process tool table (browser_* tools, chat / project /
// settings tools) served as one server — to the native loop through the hub (models see mcp__ade__<tool>) and to
// harness agents over a named pipe (`ade.exe --mcp-bridge <pipe> --mcp-caller <session token>`). Registered on the
// first frame after the hub is up; tables flagged ADE_TOOLS_BROWSER join only when the browser started.
//
//     static const McpToolDef TOOLS[] = { ... };
//     ADE_MCP_TOOLS(chats, TOOLS, 0, "chat_* manage the app's agent chats: ...")
#include "zc/mcp_server.h"

enum AdeToolsFlags : u32 {
    ADE_TOOLS_BROWSER = 1,
    ADE_TOOLS_HARNESS_ONLY = 2,         // served on the harness pipe only (the native loop has its own: ask_user)
};

struct AdeToolsReg {
    const McpToolDef* tools;
    u32 count;
    u32 flags;                  // AdeToolsFlags
    const char* instructions;   // one paragraph for the server's instructions (may be null)
    AdeToolsReg* next;
};
void ade_mcp_register(AdeToolsReg* r);
struct AdeToolsAutoReg { AdeToolsAutoReg(AdeToolsReg* r) { ade_mcp_register(r); } };
#define ADE_MCP_TOOLS(name, table, flags, instructions)                                                 \
    static AdeToolsReg name##_ade_tools = { table, (u32)ARRAY_COUNT(table), flags, instructions, nullptr }; \
    static AdeToolsAutoReg name##_ade_tools_auto(&name##_ade_tools);

struct LocalGateway;

// The pipe harnesses reach the server through ("" until it is up). [UI]
const char* ade_mcp_pipe_name();
// The assembled server core with every tool, as harnesses see it (null before registration).
const McpServerCore* ade_mcp_core();
// The in-process gateway backing the "ade" server (null before registration).
const LocalGateway* ade_mcp_gateway();
// True while the opt-in "peregrine" MCP server is registered with the hub (app/peregrine_mcp.cpp). [UI]
bool peregrine_mcp_active();
// Registers / unregisters the "peregrine" MCP server immediately to match g_config.peregrine (no wait for next frame). [UI]
void peregrine_mcp_sync();
// True once the app is shutting down: long-running tools (waits) return early.
bool ade_mcp_stopping();
// [UI] A session moved to another project (state_move_session): agent-started chat links (who started whom) follow.
void ade_spawn_moved(const char* from_project, const char* id, const char* to_project);
// [UI] A session was deleted: drop it from the agent-started chat links so it doesn't stay as a ghost child.
void ade_spawn_deleted(const char* project, const char* id);

// Chats an agent of chat `project` / `id` started with chat_new in this run of the app, oldest first (the sidebar and
// the composer list them as that chat's subagents). [UI]
struct AdeChatRef {
    char project[20];
    char id[32];
};
u32 ade_spawned_children(const char* project, const char* id, AdeChatRef* out, u32 cap);
// The chat that started chat `project` / `id` (false: none, or not in this run of the app). [UI]
bool ade_spawned_parent(const char* project, const char* id, AdeChatRef* out);
