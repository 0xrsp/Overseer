// Subagents of a chat (app/subagents.h): one list from the session's task subagents and its agent-started chats,
// and the subagent view's target.
#include "app/subagents.h"
#include "app/ade_mcp.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "agent/bgjobs.h"
#include "llm/transcript.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>

namespace {
struct SubView {
    AgentSession* parent;           // null = none
    char call_id[128];
};
}  // namespace

static SubView s_view;

static bool running_state(u8 st) { return st != SS_IDLE && st != SS_ERROR; }

static void task_item(const SubagentInfo* a, u64 now, SubItem* o) {
    *o = {};
    o->kind = SUBK_TASK;
    str_copy(o->call_id, sizeof(o->call_id), a->call_id);
    str_copy(o->title, sizeof(o->title), a->desc[0] ? a->desc : "subagent");
    o->running = a->state == SUB_RUNNING;
    o->failed = a->state == SUB_FAILED;
    char dur[48];
    const u64 end = a->end_ms ? a->end_ms : now;
    bg_fmt_duration(end > a->start_ms && a->start_ms ? end - a->start_ms : 0, dur, sizeof(dur));
    str_copy(o->elapsed, sizeof(o->elapsed), dur);
    o->quiet_state = a->state != SUB_STOPPED && !(a->state == SUB_RUNNING && a->sess_state == SS_RETRY_WAIT);
    switch (a->state) {
    case SUB_RUNNING:
        o->badge = BADGE_RUNNING;
        snprintf(o->status, sizeof(o->status), "%s \xC2\xB7 %s", a->sess_state == SS_RETRY_WAIT ? "retrying" : "running", dur);
        break;
    case SUB_FAILED:
        o->badge = BADGE_ERROR;
        snprintf(o->status, sizeof(o->status), "failed \xC2\xB7 %s", dur);
        break;
    case SUB_STOPPED: snprintf(o->status, sizeof(o->status), "stopped \xC2\xB7 %s", dur); break;
    default: snprintf(o->status, sizeof(o->status), "done \xC2\xB7 %s", dur); break;
    }
}

static bool chat_item(const AdeChatRef* r, AgentSession* locked_sess, SubItem* o) {
    *o = {};
    o->kind = SUBK_CHAT;
    str_copy(o->project, sizeof(o->project), r->project);
    str_copy(o->id, sizeof(o->id), r->id);
    const i32 open = sessui_find_open(r->project, r->id);
    u8 state = SS_IDLE;
    bool busy = false;
    if (open >= 0) {
        AgentSession* s = g_sessions.open[open].s;
        if (s != locked_sess) {
            busy = sess_busy(s);
            sess_lock_read(s);
        }
        if (const SessionHeader* h = sess_header(s)) str_copy(o->title, sizeof(o->title), h->title);
        if (const SessStatus* st = sess_status(s)) {
            state = st->state;
            if (st->queued) busy = true;
        }
        if (s != locked_sess) sess_unlock_read(s);
    } else if (const Vec<SessionHeader>* list = prj_sessions(r->project)) {
        bool found = false;
        for (u32 i = 0; i < list->count; ++i)
            if (!strcmp(list->data[i].id, r->id)) {
                str_copy(o->title, sizeof(o->title), list->data[i].title);
                found = true;
                break;
            }
        if (!found) return false;       // deleted or gone
    } else {
        return false;
    }
    if (!o->title[0]) str_copy(o->title, sizeof(o->title), "Untitled chat");
    o->running = running_state(state) || busy;
    o->badge = sessui_badge_of(state);
    if (o->badge == BADGE_NONE && o->running) o->badge = BADGE_RUNNING;
    o->failed = state == SS_ERROR;
    str_copy(o->status, sizeof(o->status), o->badge != BADGE_NONE ? sessui_badge_label(o->badge) : open >= 0 ? "idle" : "closed");
    return true;
}

u32 subs_list(u32 open_index, bool locked, SubItem* out, u32 cap, u32* running) {
    if (running) *running = 0;
    if (open_index >= g_sessions.count || !cap) return 0;
    const OpenSession* os = &g_sessions.open[open_index];
    SubagentInfo tasks[SUBS_MAX];
    if (!locked) sess_lock_read(os->s);
    const u32 nt = sess_subagents(os->s, tasks, cap < SUBS_MAX ? cap : SUBS_MAX);
    if (!locked) sess_unlock_read(os->s);
    AdeChatRef chats[SUBS_MAX];
    const u32 nc = ade_spawned_children(os->project, os->id, chats, SUBS_MAX);
    // Running ones of both kinds first, then the finished ones (each kind keeps its own order).
    const u64 now = tr_now_ms();
    AgentSession* locked_sess = locked ? os->s : nullptr;
    u32 n = 0;
    for (u32 pass = 0; pass < 2; ++pass) {
        for (u32 i = 0; i < nt && n < cap; ++i) {
            if ((tasks[i].state == SUB_RUNNING) != (pass == 0)) continue;
            task_item(&tasks[i], now, &out[n++]);
        }
        for (u32 i = 0; i < nc && n < cap; ++i) {
            SubItem it;
            if (!chat_item(&chats[i], locked_sess, &it)) continue;
            if (it.running == (pass == 0)) out[n++] = it;
        }
    }
    if (running)
        for (u32 i = 0; i < n; ++i) *running += out[i].running;
    return n;
}

void subs_open(u32 open_index, const SubItem* it) {
    if (open_index >= g_sessions.count) return;
    if (it->kind == SUBK_CHAT) {
        subview_close();
        state_open_session(it->project, it->id);
        panel_focus("Chat");
        return;
    }
    OpenSession* os = &g_sessions.open[open_index];
    AgentSession* parent = os->s;
    if (os->background) state_open_session(os->project, os->id);    // gives the tab back and activates it
    else g_sessions.active = (i32)open_index;
    subview_set(parent, it->call_id);
    panel_focus("Chat");
}

const char* subview_call(const AgentSession* s) {
    if (!s || s != s_view.parent || !s_view.call_id[0]) return nullptr;
    return s_view.call_id;
}

void subview_set(AgentSession* parent, const char* call_id) {
    s_view.parent = parent;
    str_copy(s_view.call_id, sizeof(s_view.call_id), call_id ? call_id : "");
    app_wake_in(0.0);
}

void subview_close() {
    if (s_view.parent || s_view.call_id[0]) app_wake_in(0.0);
    s_view = {};
}
