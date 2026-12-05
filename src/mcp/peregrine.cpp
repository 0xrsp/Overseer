// The "peregrine" MCP server: command classes, the gateway's tool table and finding peregrine-cli (see peregrine.h).
#include "mcp/peregrine.h"
#include "mcp/bridge.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {

// Commands that write files whatever their arguments (corpus / signatures / oplog files, dumps, projects, members).
const char* const ALWAYS_WRITE[] = {
    "corpus", "emu_dump", "export_binexport", "export_patched", "extract_members", "oplog",
    "project_add", "project_create", "project_remove", "signatures",
};
// Text exports: query when they return the text, export when given a file to write.
const char* const TEXT_EXPORTS[] = { "export_c_header", "export_json", "export_listing", "export_pseudo_c", "typelib_export" };
const char* const NAVIGATION[] = { "open_binary", "open_program" };

template <u32 N>
bool listed(const char* const (&list)[N], const char* name) {
    for (const char* s : list)
        if (!strcmp(s, name)) return true;
    return false;
}

// Any member named `key` with a value that could name a file: not only the first one (json_get) — Peregrine may
// read a later duplicate — and not only strings (a number or an array may be turned into a path too).
bool has_value(const JsonDoc* a, u32 obj, const char* key) {
    if (!a || json_kind(a, obj) != JSON_OBJECT) return false;
    for (u32 c = a->nodes.data[obj].first; c != JSON_NONE; c = a->nodes.data[c].next) {
        if (strcmp(json_key(a, c), key)) continue;
        const u8 k = json_kind(a, c);
        if (k == JSON_NULL || k == JSON_FALSE || (k == JSON_STRING && !json_str(a, c)[0])) continue;
        return true;
    }
    return false;
}

const char INSTRUCTIONS[] =
    "Peregrine reverse-engineering tools: use them for any task about what a binary does or how it works "
    "(executables, DLLs, drivers, .so / .dylib, object files, firmware, .NET / Java / Android / Wasm / Python bytecode, "
    "installers and packers) rather than hex dumps, strings or ad-hoc scripts. Start with query {\"tool\": "
    "\"open_binary\", \"args\": {\"path\": \"<absolute path>\"}}, then program_info; help lists every command and "
    "shows its arguments. Each chat has its own Peregrine: the open program, emulator sessions and undo history stay "
    "between calls. query = read-only (incl. the x64 emulator sandbox: nothing runs on the host), edit = the "
    "annotation database (names, comments, types, patches; undoable), export = writes files.";

const char CALL_SCHEMA[] =
    R"({"type":"object","properties":{)"
    R"("tool":{"type":"string","description":"Peregrine command, e.g. decompile"},)"
    R"("args":{"type":"object","description":"The command's arguments (help shows them), e.g. {\"address\": \"main\"}. Addresses are hex strings (\"0x140001000\") or names."})"
    R"(},"required":["tool"]})";

const char HELP_SCHEMA[] =
    R"({"type":"object","properties":{"tools":{"type":"array","items":{"type":"string"},)"
    R"("description":"Commands to show the arguments of, e.g. [\"decompile\", \"xrefs\"]. Omit for the command index."}}})";

void tool_help(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    gateway_help((Gateway*)user, mcp_call_ctx().caller, a, obj, out);
}
void tool_query(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    const McpCallCtx ctx = mcp_call_ctx();
    gateway_call((Gateway*)user, GW_QUERY, ctx.caller, a, obj, ctx.cancel, out);
}
void tool_edit(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    const McpCallCtx ctx = mcp_call_ctx();
    gateway_call((Gateway*)user, GW_EDIT, ctx.caller, a, obj, ctx.cancel, out);
}
void tool_export(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    const McpCallCtx ctx = mcp_call_ctx();
    gateway_call((Gateway*)user, GW_EXPORT, ctx.caller, a, obj, ctx.cancel, out);
}

const McpToolDef TOOLS[] = {
    { "help",
      "Lists Peregrine's reverse-engineering commands, grouped by the tool that runs them (no arguments), or returns "
      "the description and argument schema of the named commands. Check a command's arguments here before its first use.",
      HELP_SCHEMA, tool_help, MCP_TOOL_READONLY },
    { "query",
      "Runs a read-only Peregrine command: reverse engineering of x86 / x64 / ARM binaries (PE, ELF, Mach-O, COFF, raw "
      "firmware), .NET / Java / Android / Wasm / Python bytecode, installers and packers. Open a target first: "
      "{\"tool\": \"open_binary\", \"args\": {\"path\": \"C:/abs/app.exe\"}}. Then e.g. program_info, list_functions, "
      "list_imports, list_strings, xrefs, decompile {address}, disassemble, get_callers, search_strings, list_members, "
      "emu_call / emu_run (x64 emulator sandbox: nothing runs on the host). Lists page with cursor / limit. help lists "
      "every command.",
      CALL_SCHEMA, tool_query, MCP_TOOL_READONLY },
    { "edit",
      "Runs a Peregrine command that changes the open program's annotation database (its .pgdb, not the binary): "
      "rename, rename_variable, set_comment, set_function_type, define_type, apply_type, define, create_function, "
      "patch / patch_nop (recorded patches), undo / redo, save. Edits are undoable. Read-only commands work here too.",
      CALL_SCHEMA, tool_edit, MCP_TOOL_EDITS },
    { "export",
      "Runs a Peregrine command that writes files: export_patched, export_binexport, extract_members, emu_dump, "
      "project_create / project_add / project_remove, signatures, corpus, oplog, and the text exports (export_pseudo_c, "
      "export_listing, export_json, export_c_header, typelib_export) given an output file. Any other command works "
      "here too.",
      CALL_SCHEMA, tool_export, 0 },
};

}  // namespace

u8 peregrine_classify(const char* tool, bool read_only, const JsonDoc* args, u32 obj) {
    if (listed(ALWAYS_WRITE, tool)) return GW_EXPORT;
    if (has_value(args, obj, "output") || has_value(args, obj, "out")) return GW_EXPORT;
    if (!strcmp(tool, "save") && has_value(args, obj, "path")) return GW_EXPORT;
    if (listed(NAVIGATION, tool) || listed(TEXT_EXPORTS, tool)) return GW_QUERY;
    return read_only ? GW_QUERY : GW_EDIT;
}

bool peregrine_mcp_init(PeregrineMcp* p, const char* cmdline, const char* data_dir, const GatewayConf* limits) {
    *p = {};
    GatewayConf c = limits ? *limits : GatewayConf{};
    char env[1200] = "PEREGRINE_NO_CRASH_DIALOG=1";     // a modal dialog would hang a child nobody sees
    if (data_dir && data_dir[0]) {
        const u32 len = (u32)strlen(env);
        if ((u32)snprintf(env + len, sizeof(env) - len, "\nPEREGRINE_DATA_DIR=%s", data_dir) >= sizeof(env) - len) return false;
    }
    c.label = "Peregrine";
    c.cmdline = cmdline;
    c.env = env;
    c.tool_names[GW_QUERY] = "query";
    c.tool_names[GW_EDIT] = "edit";
    c.tool_names[GW_EXPORT] = "export";
    c.class_titles[GW_QUERY] = "read-only (analysis, navigation, emulator sandbox)";
    c.class_titles[GW_EDIT] = "changes the annotation database (undoable)";
    c.class_titles[GW_EXPORT] = "writes files";
    c.classify = peregrine_classify;
    p->gw = gateway_create(&c);
    if (!p->gw) return false;
    p->core = { "peregrine", "0.1.0", INSTRUCTIONS, TOOLS, (u32)ARRAY_COUNT(TOOLS), p->gw, nullptr, 0, ADE_MCP_CALLER_METHOD };
    return true;
}

void peregrine_mcp_free(PeregrineMcp* p) {
    gateway_destroy(p->gw);
    *p = {};
}

static bool is_file(const char* utf8) {
    wchar_t w[1024];
    if (!wide_from_utf8_trunc(w, 1024, utf8)) return false;
    const DWORD attr = GetFileAttributesW(w);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

bool peregrine_find_cli(const char* bin_dir, char* out, u32 cap) {
    wchar_t env[1024];
    const DWORD n = GetEnvironmentVariableW(L"ADE_PEREGRINE", env, 1024);
    if (n && n < 1024 && utf8_from_wide_trunc(out, cap, env) && is_file(out)) return true;
    if (!bin_dir || !bin_dir[0]) return false;
    snprintf(out, cap, "%s\\peregrine-cli.exe", bin_dir);
    return is_file(out);
}
