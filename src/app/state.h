#pragma once
// GUI process state shared by panels (UI thread only): settings, accounts, projects, the open sessions and the
// active one. Loaded at HOOK_INIT (app/state.cpp), saved when changed (debounced) and at exit.
#include "acct/accounts.h"
#include "agent/session.h"
#include "config/config.h"
#include "project/projects.h"

extern Config g_config;
extern AcctTable g_accounts;
extern ProjectTable g_projects;

constexpr u32 APP_SESSIONS_MAX = 64;
struct OpenSession {
    AgentSession* s;
    char project[20];
    char id[32];
};
struct AppSessions {
    OpenSession open[APP_SESSIONS_MAX];
    u32 count;
    i32 active;                     // index into open, -1 = none
};
extern AppSessions g_sessions;

// Mark state dirty: saved within ~1 s (and at exit). With --ini none nothing is written.
void state_config_changed();
void state_accounts_changed();
void state_projects_changed();
// The MCP server list in g_config changed: re-applies it to the hub (starts / stops / restarts servers).
void state_mcp_changed();

// Session management.
AgentSession* state_active_session();
// Opens (or focuses when already open) a saved session; makes it active.
AgentSession* state_open_session(const char* project_id, const char* session_id);
// Creates a session in a project with the project / global defaults; makes it active.
AgentSession* state_new_session(const char* project_id);
void state_close_session(i32 index);

// Builds the TurnContext for a send in `project_id` with `account` (strings point into static buffers valid until
// the next call). False when the project / account is missing.
bool state_turn_context(const char* project_id, u32 account, TurnContext* out);
