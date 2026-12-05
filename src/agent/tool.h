#pragma once
// Agent tool table (DESIGN.md 6): one static ToolDef row per tool in src/agent/tools_*.cpp, self-registered:
//
//     static void run_read(ToolCtx* ctx, const JsonDoc* a, u32 args, ToolResult* out) { ... }
//     static const ToolDef s_read = { "read", "Reads a file ...", R"({"type":"object",...})", TOOL_READONLY, "path", run_read };
//     TOOL_REGISTER(s_read);
//
// The agent loop: tools_specs() for the request, tool_find() + perm_check() (perm.h, via tool_perm_request) for each
// call, then tool_run(). Model-supplied arguments are untrusted: every tool validates and bounds them.
#include "agent/bgjobs.h"
#include "agent/proc.h"
#include "core/json.h"
#include "core/vec.h"
#include "llm/provider.h"

struct Checkpoints;
struct PermRequest;
struct PermRule;

enum ToolFlags : u32 {
    TOOL_READONLY = 1,      // no side effects outside the session (todo_write counts as read-only)
    TOOL_WRITES = 2,        // changes files (checkpointed)
    TOOL_EXEC = 4,          // runs programs
    TOOL_NETWORK = 8,
};

// ---- session state the tools update (plain data; the UI reads it) ----

enum TodoStatus : u8 { TODO_PENDING, TODO_IN_PROGRESS, TODO_COMPLETED };
constexpr u32 TODO_MAX = 64;
struct TodoItem {
    char content[512];
    u8 status;              // TodoStatus
};
struct TodoList {
    TodoItem items[TODO_MAX];
    u32 count;
    u32 version;            // bumped on every todo_write
};

// Background shells (shell run_in_background): agent/bgjobs.h.

// ---- calls ----

struct ToolCtx {
    const char* root;               // project folder (normalized absolute path); relative paths resolve against it
    const char* const* extra_roots; // more folders the tools may touch
    u32 extra_root_count;
    const char* bash_path;          // Git Bash bin\bash.exe (gitbash_find) or null -> cmd.exe fallback
    const char* bin_dir;            // bundled rg / fd / jq / python, prepended to the shell's PATH; may be null
    Checkpoints* cp;                // may be null (no checkpoints)
    TodoList* todos;                // may be null
    BgJobs* jobs;                   // may be null (no background shells)
    const volatile bool* cancel;    // set by the UI to stop a running tool; may be null
    bool allow_outside;             // the user approved this call although it touches a path outside the roots
    const PermRule* rules;          // the session's permission rules: walks leave out what deny / ask rules match
    u32 rule_count;
    void* user;
    void (*on_output)(void* user, const char* bytes, u32 len);  // live shell output (reader thread); may be null
};

struct ToolResult {
    Vec<char> text;                 // for the model (NUL-terminated)
    bool is_error;
    Vec<char> image_b64;            // read of an image / PDF: base64 data (empty otherwise)
    char image_mime[32];            // "image/png", "application/pdf", ...
    Vec<char> changed;              // files written by this call: NUL-separated absolute paths (Changes panel)
    u32 changed_count;
};
void tool_result_free(ToolResult* r);

typedef void (*ToolRunFn)(ToolCtx* ctx, const JsonDoc* args, u32 obj, ToolResult* out);

struct ToolDef {
    const char* name;
    const char* description;        // for the model
    const char* schema_json;        // JSON Schema of the arguments object
    u32 flags;                      // ToolFlags
    const char* subject_arg;        // argument permission rules match: "path", "command" or null
    ToolRunFn run;
};

void tool_register(const ToolDef* d);
struct ToolAutoReg { ToolAutoReg(const ToolDef* d) { tool_register(d); } };
#define TOOL_REGISTER(var) static ToolAutoReg var##_autoreg(&var)

const ToolDef* tool_find(const char* name);
u32 tool_count();
const ToolDef* tool_at(u32 i);      // sorted by name (stable request order -> prompt caching)
// Specs of every tool whose flags don't intersect `exclude_flags`, in tool_at order. Returns the count written.
u32 tools_specs(ToolSpec* out, u32 cap, u32 exclude_flags);
// Parses the arguments JSON and runs the tool. Invalid JSON / non-object arguments give an error result.
void tool_run(const ToolDef* d, ToolCtx* ctx, const char* args_json, u32 len, ToolResult* out);
// Fills a permission request (perm.h) from parsed arguments; strings point into `args`.
void tool_perm_request(const ToolDef* d, const JsonDoc* args, u32 obj, PermRequest* req);

// ---- helpers for tool implementations ----

const char* targ_str(const JsonDoc* a, u32 obj, const char* key, u32* len = nullptr);  // null when absent / not a string
bool targ_u64(const JsonDoc* a, u32 obj, const char* key, u64* out);   // false when absent or not a non-negative integer
bool targ_has(const JsonDoc* a, u32 obj, const char* key);
bool targ_bool(const JsonDoc* a, u32 obj, const char* key, bool def);
// "path", or "file_path" (the name some models are trained on).
const char* targ_path(const JsonDoc* a, u32 obj);

void tres_append(ToolResult* r, const char* s, u32 len);
void tres_printf(ToolResult* r, const char* fmt, ...);
void tres_error(ToolResult* r, const char* fmt, ...);      // replaces the text and sets is_error
void tres_changed(ToolResult* r, const char* path);

bool tool_cancelled(const ToolCtx* ctx);
bool tool_in_roots(const ToolCtx* ctx, const char* abs_path);
// Inside a root and still inside it with links (junctions, symlinks) followed (fsutil.h fs_confine).
bool tool_confined(const ToolCtx* ctx, const char* abs_path);
// Walks (grep / glob / list of a folder): whether a deny / ask rule hides entries of `tool` at all, and this one.
bool tool_walk_filters(const ToolCtx* ctx, const char* tool);
bool tool_walk_hides(const ToolCtx* ctx, const char* tool, const char* abs_path);
// Resolves a model-supplied path (absolute or root-relative) and checks it is inside a root, links followed (unless
// the call was approved: allow_outside); false with an error result otherwise. `arg` null/empty gives the root itself when allow_empty.
bool tool_path(const ToolCtx* ctx, const char* arg, bool allow_empty, char* out, u32 cap, ToolResult* res);
// Root-relative with '/' when inside the root, else the absolute path.
void tool_display_path(const ToolCtx* ctx, const char* abs_path, char* out, u32 cap);
