#pragma once
// Shared pieces of the ade app tools (ade_mcp_*.cpp): chats, projects, settings. Tool functions run on agent workers /
// pipe threads; everything touching app state (g_sessions, g_projects, g_config, g_accounts, AgentSession) runs in a
// call marshaled to the UI thread (ade_run). Authority rules: agent/delegate.h.
#include "acct/accounts.h"
#include "agent/delegate.h"
#include "agent/session.h"
#include "app/ade_mcp.h"
#include "zc/json.h"
#include "project/projects.h"

constexpr u32 ADE_UI_TIMEOUT = 5000;            // ms per marshaled call
constexpr u32 ADE_SPAWN_DEPTH_MAX = 3;          // chats started by chats started by ... (the user's own chat = 0)
constexpr u32 ADE_SPAWN_RUNNING_MAX = 8;        // agent-started chats running at once
constexpr u32 ADE_REF_CAP = 64;                 // "<project>/<session id>"

// One tool call: arguments (read-only, safe to read on the UI thread during the call), the caller's token and the
// result text being built.
struct AdeReq {
    const JsonDoc* a;
    u32 o;
    char token[MCP_CALLER_CAP];
    const volatile bool* cancel;
    Vec<char> text;
    bool error;
    void* data;                 // tool-specific
};

void ade_begin(AdeReq* r, const JsonDoc* a, u32 o);
void ade_finish(AdeReq* r, McpToolResult* out);         // frees r
void ade_printf(AdeReq* r, const char* fmt, ...);
void ade_append(AdeReq* r, const char* s, u32 len);
bool ade_errorf(AdeReq* r, const char* fmt, ...);       // replaces the text, marks an error; returns false
// Runs fn(r) on the UI thread. False (error set) when the app didn't run it (busy, shutting down).
bool ade_run(AdeReq* r, void (*fn)(AdeReq*));
// Waits ms in short steps; false when the call was cancelled or the app is shutting down.
bool ade_sleep(AdeReq* r, u32 ms);

// Arguments.
const char* ade_str(const AdeReq* r, const char* key);         // "" when absent / not a string
bool ade_has(const AdeReq* r, const char* key);
bool ade_bool(const AdeReq* r, const char* key, bool def);
i64 ade_int(const AdeReq* r, const char* key, i64 def);

// ---- [UI] helpers ----

// Folders + mode of a session, project or chat as delegate.h sees them.
struct AdeScope {
    DelegateScope d;
    char roots[PROJECT_ROOTS_MAX][512];
    const char* ptrs[PROJECT_ROOTS_MAX];
};
// A project's folders ("chats": scratch) with `mode`. False when the project is unknown.
bool ade_scope_of(const char* project_id, u8 mode, AdeScope* out);

struct AdeCaller {
    AgentSession* s;            // null: not one of the open sessions (unknown caller)
    char project[20], id[32];
    u32 depth;                  // agent-start depth of the caller's chat (0: the user's own)
    AdeScope scope;             // mode + folders (unknown: ask mode, no folders)
};
void ade_caller(const AdeReq* r, AdeCaller* out);
// Folders + mode of an existing chat: its project's, or for a project-less chat its own scratch folder, which counts
// as the caller's (delegate.h `scratch`) only when the caller started that chat: another chat's scratch folder is
// somebody else's work.
void ade_scope_of_chat(const char* project, const char* id, u8 mode, const AdeCaller* c, AdeScope* out);
// Whether the caller may read a chat's messages (chat_read / chat_wait): its own, ones it started, ones in its own
// project or in folders it covers, anything in full mode. Other projects' and the user's other chats stay private.
bool ade_chat_readable(const AdeCaller* c, const char* project, const char* id);
// Whether `path` (absolute, normalized) lies inside the caller's folders, links followed; the scratch folder of a
// project-less chat `project`/`id` counts when the caller started it. Touches the file system: check the path is
// local first.
bool ade_in_caller_folders(const AdeCaller* c, const char* project, const char* id, const char* path);

// Finds a chat by reference (delegate_parse_ref; a bare id is looked up among open chats, then every project's
// session files). Fills project / id; *open = its index in g_sessions.open or -1. False (error set) when unknown.
bool ade_find_chat(AdeReq* r, const char* ref, char* project, char* id, i32* open);
// "running (tool: shell)", "idle", "waiting for the user to allow shell: rm x", ...; done = no turn is running or
// the chat waits for the user.
void ade_chat_state(AgentSession* s, char* out, u32 cap, bool* done, bool detail);   // detail: the pending ask / error text
// Account by id ("3") or label (case-insensitive). Null (error set) when none / disabled.
const Account* ade_find_account(AdeReq* r, const char* key);
// Session settings with the authority check: mode `want_mode` (PERM_MODE_COUNT = the default, lowered to what the
// caller may give) in `scope`. False (error set) when the caller may not.
bool ade_check_mode(AdeReq* r, const AdeCaller* c, AdeScope* scope, u8 want_mode, u8* out_mode, bool* lowered);

// Agent-started chats (UI thread, this run of the app).
void ade_spawn_note(const char* project, const char* id, const AdeCaller* parent);
u32 ade_spawn_depth(const char* project, const char* id);
bool ade_spawned_by(const char* project, const char* id, const AdeCaller* parent);
u32 ade_spawn_running();                     // agent-started chats with a turn running
void ade_ms_text(u64 unix_ms, char* out, u32 cap);      // "2026-12-04 15:30" local time
