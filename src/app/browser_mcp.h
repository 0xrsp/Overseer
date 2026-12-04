#pragma once
// The browser MCP (DESIGN.md §8): browser_* tools over CDP on the embedded browser, served as the in-process MCP
// server "ade" (models see mcp__ade__browser_*) and over a named pipe for harnesses (`ade.exe --mcp-bridge <pipe>`).
// Registered with the hub on the first frame the browser is ready; not registered when it is unavailable.
#include "core/types.h"

struct McpServerCore;

// The pipe harnesses reach the same tools through ("" until the server is up). [UI]
const char* browser_mcp_pipe_name();
// The server core (tests / other in-process callers). Its tool functions run on any thread except the UI thread.
const McpServerCore* browser_mcp_core();
