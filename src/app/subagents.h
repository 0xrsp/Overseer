#pragma once
// Subagents of a chat (DESIGN.md §12): the `task` tool's inner agents of an open session (agent/session.h
// sess_subagents) and the chats its agent started with chat_new (app/ade_mcp.h). The sidebar nests them under their
// chat, the Chat panel shows "N subagents working" above the composer, and a task subagent opens in the subagent
// view: the Chat panel shows its transcript (live) in place of the chat's until the user goes back. UI thread only.
#include "zc/types.h"

struct AgentSession;

enum SubKind : u8 { SUBK_TASK, SUBK_CHAT };

struct SubItem {
    u8 kind;                // SubKind
    bool running;
    u8 badge;               // SessBadge of a running / waiting / failed one (BADGE_NONE: finished)
    bool failed;
    bool quiet_state;       // SUBK_TASK: running / done / failed, which the row's dot or check already shows
    char call_id[128];     // SUBK_TASK: the task call
    char project[20];       // SUBK_CHAT: the chat
    char id[32];
    char title[256];
    char status[64];        // "running · 1 min 5 s", "done · 40 s", "waiting for you", ...
    char elapsed[32];       // SUBK_TASK: "1 min 5 s" (running: so far)
};
constexpr u32 SUBS_MAX = 32;

// Subagents of open session `open_index` (g_sessions.open), running first. `locked`: the caller holds that session's
// sess_lock_read (the Chat panel), else it is taken here. `*running` (may be null) gets how many are running.
u32 subs_list(u32 open_index, bool locked, SubItem* out, u32 cap, u32* running);
// Shows one: a task subagent in the subagent view (its chat becomes the active one), a chat in its tab.
void subs_open(u32 open_index, const SubItem* it);

// ---- subagent view ----
// The task call shown in place of chat `s` (the active session), or null.
const char* subview_call(const AgentSession* s);
void subview_set(AgentSession* parent, const char* call_id);
void subview_close();
