#pragma once
// Named-pipe host for an in-process MCP server (GUI side): harnesses reach it through `ade.exe --mcp-bridge <name>`
// (mcp/bridge.h). Pipe "\\.\pipe\multi-acc-ade-mcp-<pid>-<128-bit random hex>", DACL = the current user only,
// PIPE_REJECT_REMOTE_CLIENTS; up to 16 concurrent clients, each served on its own thread (its requests in order).
// Pattern from peregrine's src/mcp/host.cpp.
#include "mcp/server.h"

struct McpPipeHost;

// Starts listening; `name_out` receives the pipe name (UTF-8). Null on failure. The core must outlive the host.
McpPipeHost* mcp_pipe_host_start(const McpServerCore* core, char* name_out, u32 cap);
// Stops listening, disconnects every client and joins their threads. Safe on null.
void mcp_pipe_host_stop(McpPipeHost* h);
u32 mcp_pipe_host_clients(McpPipeHost* h);     // currently connected
