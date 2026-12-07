#pragma once
// GUI process state shared by panels (UI thread only): settings, accounts, projects, the open sessions and the
// active one. Loaded at HOOK_INIT (app/state.cpp), saved when changed (debounced) and at exit.
#include "acct/accounts.h"
#include "agent/session.h"
#include "config/config.h"
#include "project/chats.h"
#include "project/projects.h"

extern Config g_config;
extern AcctTable g_accounts;
extern ProjectTable g_projects;

constexpr u32 APP_SESSIONS_MAX = 64;
struct OpenSession {
    AgentSession* s;
    char project[20];
    char id[32];
    bool background;                // its tab was closed while a turn ran: no tab, closed once the turn ends
    bool keep_tasks;                // background: stays open while its background tasks run too (archived, kept)
};
struct AppSessions {
    OpenSession open[APP_SESSIONS_MAX];
    u32 count;
    i32 active;                     // index into open, -1 = none; never a background session
};
extern AppSessions g_sessions;

// Mark state dirty: saved within ~1 s (and at exit). With --ini none nothing is written.
void state_config_changed();
void state_accounts_changed();
void state_projects_changed();
// The MCP server list in g_config changed: re-applies it to the hub (starts / stops / restarts servers).
void state_mcp_changed();

// Session management. Project ids may be CHATS_ID (project/chats.h): project-less chats, not in g_projects.
AgentSession* state_active_session();
// Opens (or finds when already open) a saved session; `activate` makes it the active one (else a background tab; a
// session running without a tab stays so). Null when it can't be read or APP_SESSIONS_MAX sessions are open.
AgentSession* state_open_session(const char* project_id, const char* session_id, bool activate = true);
// The settings a new session in the project starts with: project defaults, else the account's own, else Settings →
// Models; mode from the project / global default. False when the project is unknown.
bool state_session_defaults(const char* project_id, SessionSettings* out);
// Creates a session in a project with `st` (null = state_session_defaults); `activate` makes it the active one.
AgentSession* state_create_session(const char* project_id, const SessionSettings* st, bool activate);
inline AgentSession* state_new_session(const char* project_id) { return state_create_session(project_id, nullptr, true); }
inline AgentSession* state_new_chat() { return state_new_session(CHATS_ID); }
// Closes an open session. An untitled one with no messages (a chat: no scratch folder) is deleted too, as it is
// when another session becomes active (unless a composer draft was typed into it) or at exit; true when that happened.
bool state_close_session(i32 index);
// Closes a session's tab (the tab strip, the panel's Close, chat_update): an idle session is closed
// (state_close_session); one whose turn runs or has messages queued keeps running without a tab (`background`) and is
// closed when it goes idle. Opening it again (state_open_session with `activate`, state_show_tab) gives the tab back.
// `keep_tasks`: running background tasks (sess_bg_running) keep it open the same way, else they end with it.
// True when it kept running.
bool state_close_tab(i32 index, bool keep_tasks = false);
// Gives a background session its tab back (not activated).
void state_show_tab(i32 index);
// Moves a session to another project (CHATS_ID = the Chats group; sess_move: its next turn works in the new folder).
// An open one must be idle: it is reopened from the new place in the same tab. Its draft and agent-started-chat
// links follow; a chat's scratch folder stays where it is (moving it back finds it again). False with the reason in
// `why` when it can't (same / unknown project, running, the id is taken there).
bool state_move_session(const char* from_project, const char* session_id, const char* to_project, char* why, u32 cap);

// Model defaults (Settings → Models). The slot of an account (MSLOT_COUNT: none, e.g. OpenAI-compatible).
u8 state_model_slot(const Account* a);
// The model + effort a session on `a` starts with: the account's own, else its Settings → Models slot, else the
// first model the account offers; the effort clamped to the model's levels (EFF_DEFAULT only for models without
// reasoning control). `model` is "" only when nothing is known (a harness that hasn't listed its models yet).
void state_account_defaults(const Account* a, char* model, u32 cap, u8* effort);
// Fills an empty model / EFF_DEFAULT effort of `st` from state_account_defaults. True when it changed something.
bool state_settings_resolve(SessionSettings* st);
// Moves `st` to account `a`: a new model + effort unless `old` was of the same kind (same Settings → Models slot).
void state_switch_account(SessionSettings* st, const Account* old, const Account* a);
// Account dropdown title: append the provider / harness only when it differs from the account label.
void state_account_title(const Account* a, char* out, u32 cap);

// Display name of a project id: "Chats", the project's name, else the id.
const char* state_project_name(const char* project_id);
// Working folder of a session: the project's main root, or for a chat its scratch folder (created when `create`).
// False when there is none.
bool state_session_root(const char* project_id, const char* session_id, bool create, char* out, u32 cap);

// Builds the TurnContext for a send in session `session_id` of `project_id` with `account` (strings point into
// static buffers valid until the next call). Chats get their scratch folder (created here, i.e. on the first send)
// and no instruction files. False when the project / account is missing or the folder can't be made.
bool state_turn_context(const char* project_id, const char* session_id, u32 account, TurnContext* out);
