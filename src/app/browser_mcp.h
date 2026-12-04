#pragma once
// The browser MCP tools (DESIGN.md §8): browser_* over CDP on the embedded browser, part of the app's "ade" MCP
// server (app/ade_mcp.h; models see mcp__ade__browser_*). They join the server only when the browser started.
// Tool functions run on any thread except the UI thread.
#include "core/types.h"
