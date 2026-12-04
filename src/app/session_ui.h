#pragma once
// Session UI glue shared by the Chat, Projects and Changes panels (UI thread).
//
// Reads happen under sess_lock_read; sess_* actions must not run while the read lock is held (the session takes its
// write lock inside them). Panels that draw under the lock queue their actions with sessui_queue_* and the Chat panel
// runs them with sessui_flush after sess_unlock_read.
#include "agent/session.h"
#include "imgui.h"

// ---- dev demo states (DESIGN §13 dev variables): set and not "0" ----
bool demo_env(const char* name);
// Demo transcript in the Chat panel when no session is open: ADE_DEMO_CHAT or any ADE_DEMO_PERMISSION / _QUESTION /
// _TODOS / _STATUS / _MESSAGES.
bool demo_chat();

// ---- badges ----
enum SessBadge : u8 { BADGE_NONE, BADGE_RUNNING, BADGE_WAITING, BADGE_ERROR };
u8 sessui_badge_of(u8 state);                       // SessState -> SessBadge
// The badge of an open session (takes the read lock briefly; don't call while holding it).
u8 sessui_badge(AgentSession* s);
ImVec4 sessui_badge_color(u8 badge);
const char* sessui_badge_label(u8 badge);           // "running", "waiting for you", "error"
// Small dot (running: pulsing). Requests redraws while animating.
void sessui_draw_dot(ImDrawList* dl, ImVec2 center, f32 r, u8 badge);
// Index in g_sessions.open, -1 when not open.
i32 sessui_find_open(const char* project_id, const char* session_id);

// ---- queued actions (run by sessui_flush) ----
void sessui_queue_send(AgentSession* s, const char* text);
void sessui_queue_stop(AgentSession* s);
void sessui_queue_settings(AgentSession* s, const SessionSettings* st);
void sessui_queue_permission(AgentSession* s, u8 answer, const char* deny_message);
void sessui_queue_question(AgentSession* s, const char* answer);
void sessui_queue_rewind(AgentSession* s, u32 keep, const char* restore_text);
void sessui_queue_retry(AgentSession* s);                   // sess_retry with a fresh TurnContext
void sessui_queue_compact(AgentSession* s, const char* focus);
void sessui_queue_clear(AgentSession* s);                   // new session in s's project
void sessui_flush();

// Composer slash commands (session_ui_slash.h). True when `text` is one (it's handled, not sent): actions are
// queued, so it may run while s is read-locked. Feedback goes to the flash line.
bool sessui_slash(AgentSession* s, const char* text);
// Opens the rewind picker of the active session (chat_rewind.cpp).
void chat_rewind_pick();

// Short-lived message in the chat status line ("Rewound 3 files", send failures).
void sessui_flash(const char* text, bool error);
const char* sessui_flash_text(bool* error);         // null when none / expired
