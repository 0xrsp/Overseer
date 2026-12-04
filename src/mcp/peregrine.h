#pragma once
// Peregrine (github.com/0xrsp/peregrine-decomp), the bundled reverse-engineering tool (DESIGN.md §9, §11): its MCP
// server `peregrine-cli mcp` behind an MCP gateway (mcp/gateway.h) served in-process as the "peregrine" server, so
// models see four small tools instead of its 129:
//   help     command index / argument schemas                          read-only
//   query    read-only analysis, open_binary, emulator (sandboxed)     read-only
//   edit     the annotation database (.pgdb; undoable)                 like a file edit
//   export   commands that write files (export_*, extract_members, ...)  like running a program
// One peregrine-cli per calling session (the open program, emulator sessions and undo history persist).
#include "mcp/gateway.h"

// Command → gateway class (pure). Writes files: always for the ALWAYS_WRITE commands, and for any command given an
// output path ("output" / "out", or save's "path"). open_binary / open_program are navigation (query). Otherwise
// Peregrine's readOnlyHint decides between query and edit; the text exports (export_pseudo_c, ...) are query when
// they return text.
u8 peregrine_classify(const char* tool, bool read_only, const JsonDoc* args, u32 obj);

struct PeregrineMcp {
    Gateway* gw;
    McpServerCore core;         // core.user = gw
};

// `cmdline`: the server's command line (`"<peregrine-cli.exe>" mcp`). `data_dir`: PEREGRINE_DATA_DIR for the children
// (databases and analysis cache; null / "" = Peregrine's own, shared with the user's Peregrine GUI). Children never
// show a crash dialog. `limits` may be null (defaults); only its numbers are used. False when the gateway can't be
// created.
bool peregrine_mcp_init(PeregrineMcp* p, const char* cmdline, const char* data_dir, const GatewayConf* limits);
void peregrine_mcp_free(PeregrineMcp* p);

// peregrine-cli.exe: the ADE_PEREGRINE environment variable (a local build) when it names a file, else
// <bin_dir>\peregrine-cli.exe (bundled). False when neither exists.
bool peregrine_find_cli(const char* bin_dir, char* out, u32 cap);
