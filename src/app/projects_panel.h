#pragma once
// The "Projects" panel (left): the pinned "Chats" group (project-less chats, project/chats.h), then projects in
// last-used order, each expandable to its sessions (newest first, badges for open ones), search over session titles,
// context menus (app/projects_panel*.cpp). File > New chat / Ctrl+N live here too.
#include "zc/vec.h"
#include "project/session_store.h"

// Folder picker for "Add project…": IFileOpenDialog (FOS_PICKFOLDERS) on its own thread so the UI keeps drawing; the
// picked folder is added as a project (and gets a new session) on a later frame. No-op while a picker is open.
void prj_pick_start();
// The folder picked since the last call (UTF-8), once. False when none.
bool prj_pick_take(char* out, u32 cap);

// Adds a folder as a project (or finds it), marks it used and starts a session in it.
void prj_add_folder(const char* path);

// Session list cache (projects_panel_sessions.cpp): session_list per project, refreshed when stale.
const Vec<SessionHeader>* prj_sessions(const char* project_id);
void prj_sessions_invalidate(const char* project_id);   // null = all

// Context menus and their confirmation dialogs (projects_panel_menu.cpp). The menu functions run inside BeginPopup.
void prj_session_menu(const char* project_id, const SessionHeader* h);
void prj_project_menu(const char* project_id);
void prj_dialogs_draw();
// "Remove from list": drops the project (folder, files and saved sessions stay on disk) and closes its open sessions.
void prj_remove_project(const char* project_id);
// Deletes a saved session as the panel's Delete… does: closes it when open (a running turn is stopped), deletes its
// file, checkpoints and composer draft, and for a chat with `delete_scratch` its scratch folder. False when the
// session file couldn't be deleted; *scratch_failed when some scratch files stayed (in use).
bool prj_delete_session(const char* project, const char* session, bool delete_scratch, bool* scratch_failed);
// Pin / archive (SessionFlag bits) of a session, applied after the panel drew (open sessions keep them in memory).
// Archiving closes the session's tab (state_close_tab) and shows a toast with Undo (app/toast.h), which puts h->flags
// back and reopens the tab. Archiving a session whose background tasks run asks first: stop them, or keep them
// running (the session stays open without a tab until they end: state_close_tab `keep_tasks`).
void prj_set_session_flags(const char* project_id, const SessionHeader* h, u8 flags);
// Moves a session to another project (CHATS_ID = the Chats group) after the panel drew (state_move_session; a toast
// with Undo). Dragging a session row onto another group does the same.
void prj_move_session(const char* project_id, const char* session_id, const char* title, const char* to_project);

// Subagents nested under an open chat's row (projects_panel_subs.cpp, app/subagents.h). prj_subs_toggle draws the
// fold chevron in the left margin of the row at (ax, ay) when open session `open_index` has any and returns whether
// its list is unfolded (by default while one is running); prj_subs_rows then draws them below the row.
bool prj_subs_toggle(u32 open_index, f32 ax, f32 ay, f32 row_h);
void prj_subs_rows(u32 open_index);
