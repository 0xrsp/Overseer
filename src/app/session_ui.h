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
struct AttachFile;
// With attachments: true when queued, and the op owns them (moved out of `atts`, which the caller zeroes without
// freeing); false: still the caller's.
bool sessui_queue_send(AgentSession* s, const char* text, AttachFile* atts = nullptr, u32 att_count = 0);
void sessui_queue_stop(AgentSession* s);
void sessui_queue_unqueue(AgentSession* s, u32 queued_id);     // sess_unqueue
void sessui_queue_send_now(AgentSession* s, u32 queued_id);    // sess_send_now
void sessui_queue_settings(AgentSession* s, const SessionSettings* st);
void sessui_queue_permission(AgentSession* s, u8 answer, const char* deny_message);
void sessui_queue_question(AgentSession* s, const char* answer);
void sessui_queue_rewind(AgentSession* s, u32 keep, const char* restore_text);
void sessui_queue_unsend(AgentSession* s, u32 keep);
// Executes a confirmed unsend (takes ownership of `atts`, zeroes them).
void sessui_confirm_unsend(AgentSession* s, u32 keep, const char* restore_text, AttachFile* atts, u32 att_count);
void sessui_queue_retry(AgentSession* s);                   // sess_retry with a fresh TurnContext
void sessui_queue_compact(AgentSession* s, const char* focus);
void sessui_queue_clear(AgentSession* s);                   // new session in s's project
void sessui_queue_watch(AgentSession* s, const char* target);   // sess_pr_watch (target as typed after /watch)
void sessui_queue_review(AgentSession* s, const char* arg);     // /review: review PR and fix all findings
void sessui_flush();

// Composer slash commands (session_ui_slash.h). True when `text` is one (it's handled, not sent): actions are
// queued, so it may run while s is read-locked. Feedback goes to the flash line.
bool sessui_slash(AgentSession* s, const char* text);
// The values the argument of `cmd` (SlashCmd) can take for s (accounts, models, effort levels, modes), in display
// order; 0 for commands without a list. For the composer's argument popup; picking on send uses the same lists.
struct SlashArg;
u32 sessui_slash_args(AgentSession* s, u8 cmd, SlashArg* out, u32 cap);
// Opens the rewind picker of the active session (chat_rewind.cpp).
void chat_rewind_pick();

// ---- usage / effort helpers (session_ui_usage.cpp) ----
struct ModelCaps;
// Effort levels for an account's model: harness accounts → the levels the agent advertised (catalog rows), else
// the capability table (model_caps). Never null when `a` is set.
const ModelCaps* sessui_effort_caps(const Account* a, const char* model, ModelCaps* scratch);
// Display name of a model id ("Opus 5.5" for the harness id "opus"; the capability table's name for API models);
// the id itself when unknown. Valid until the next call.
const char* sessui_model_name(u8 provider, u32 account, const char* id);
// Short usage text of an account (account rows, dropdown hints): plan windows for harness accounts, today's
// tokens / cost for API accounts; "" when nothing is known.
void sessui_account_usage(const Account* a, char* out, u32 cap);
// Background refresh of a Claude Code account's plan usage (/usage, no model turn) when the last one is older than
// `max_age_ms`. Automatic refreshes (forced = false) are skipped in scripted runs (--ini none). Never blocks.
void sessui_usage_refresh(const Account* a, u32 max_age_ms, bool forced);
// Dev: ADE_DEMO_PLAN=1 fills made-up plan usage for every harness account (GUI checks without a real agent).
void sessui_usage_demo();

// Short-lived message in the chat status line ("Rewound 3 files", send failures).
void sessui_flash(const char* text, bool error);
const char* sessui_flash_text(bool* error);         // null when none / expired
