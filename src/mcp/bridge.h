#pragma once
// Our side of the MCP named pipes (zc/pipe.h, zc/mcp_server.h): the pipe hosts that serve the app's in-process MCP
// servers, and `ade.exe --mcp-bridge <pipe name>`, which relays a harness's stdio to one of them byte-exact in both
// directions. When stdin ends, a flush request (method "ade/flush", random id) is sent and replies are still relayed
// until its answer arrives (bounded), so no reply in flight is lost; the flush answer itself is not forwarded.
#include "zc/mcp_server.h"

// Notification naming the app session a pipe connection serves (McpServerCore.caller_method of our servers).
constexpr const char* ADE_MCP_CALLER_METHOD = "ade/caller";

// Pipe host for one of our servers: "\\.\pipe\multi-acc-ade-mcp-<pid>-<32 hex>", current user only, at our integrity
// level. Null when it couldn't start.
McpPipeHost* ade_pipe_host_start(const McpServerCore* core, char* name_out, u32 cap);

// Entry for main(): finds "--mcp-bridge <name>" in argv, connects (the pipe must be owned by the current user) and
// relays stdin / stdout. Returns the process exit code (0 = clean end, 1 = couldn't connect / bad arguments).
// `--mcp-caller <token>` (optional): the app session the harness serves, sent to the host first as the notification
// {"method":"ade/caller","params":{"token"}} (zc/mcp_server.h McpCallCtx).
int mcp_bridge_main(int argc, wchar_t** argv);
// The `ade/caller` line for argv's --mcp-caller ("" when absent). False when the token is malformed.
bool mcp_bridge_caller_line(int argc, wchar_t** argv, char* out, u32 cap);

// The relay itself, on handles (tests drive it with anonymous pipes). `pipe_rd` / `pipe_wr` may be the same duplex
// handle (overlapped or not). Returns when either side ends; flush_ms bounds the wait for the flush answer.
int mcp_bridge_relay(void* in, void* out, void* pipe_rd, void* pipe_wr, u32 flush_ms = 5000);
