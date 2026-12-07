// The Chat panel's view of the active session (app/chat_internal.h): read lock around the frame, send / stop
// handlers, the empty state, the pinned todo list, the status line and the no-account box.
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/demo_transcript.h"
#include "app/md_flow.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "acct/plan_usage.h"
#include "zc/json.h"
#include "llm/models.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "text/usage_fmt.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <string.h>
#include <windows.h>

static AgentSession* s_locked;          // read-locked between begin / end
static AgentSession* s_shown;           // session shown last frame
static const Transcript* s_shown_tr;
static u32 s_shown_count, s_shown_gen;
static char s_shown_call[128];          // subagent shown last frame ("" = the chat itself)
static SubagentView s_sub;              // the subagent view's transcript, locked between begin / end

AgentSession* chat_session_current() { return s_locked; }
const SubagentView* chat_subview() { return s_locked && s_sub.tr ? &s_sub : nullptr; }

static bool on_send(void*, const char* text, AttachFile* atts, u32 att_count) {
    if (!s_locked || sessui_slash(s_locked, text)) return false;      // "/compact", "/model x", ...: files stay
    return sessui_queue_send(s_locked, text, atts, att_count) && att_count;
}
static void on_stop(void*) {
    if (s_locked) sessui_queue_stop(s_locked);
}

static bool running_state(u8 st) { return st != SS_IDLE && st != SS_ERROR; }

bool chat_session_begin() {
    AgentSession* s = state_active_session();
    if (!s) {
        if (s_shown) {
            chat_set_transcript(nullptr);
            chat_set_live(nullptr, false);
            s_shown = nullptr;
        }
        subview_close();
        chat_set_send_handler(nullptr, nullptr);
        chat_set_stop_handler(nullptr, nullptr);
        chat_draft_switch(nullptr, nullptr);
        return demo_chat();
    }
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    if (!t) {
        sess_unlock_read(s);
        return false;
    }
    s_locked = s;
    if (const SessionHeader* h = sess_header(s)) chat_draft_switch(h->project, h->id);
    const SessStatus* st = sess_status(s);
    const u32 gen = st ? st->tr_gen : 0;
    // The subagent view: one of this chat's task subagents in place of its transcript (another chat closes it).
    const char* call = subview_call(s);
    if (!call) subview_close();
    if (call && !sess_subagent_lock(s, call, &s_sub)) {
        subview_close();
        call = nullptr;
    }
    const Transcript* shown = call ? s_sub.tr : t;
    if (s != s_shown || strcmp(call ? call : "", s_shown_call)) chat_scroll_to_bottom();
    // Replaced / cut transcripts (compaction, rewind, retry, a subagent's moving to its finished run) need a fresh view.
    if (s != s_shown || shown != s_shown_tr || shown->msgs.count < s_shown_count || gen != s_shown_gen) {
        chat_set_transcript(shown);
        chat_transcript_reset();
    }
    s_shown = s;
    s_shown_tr = shown;
    s_shown_count = shown->msgs.count;
    s_shown_gen = gen;
    str_copy(s_shown_call, sizeof(s_shown_call), call ? call : "");
    if (call) {             // read only: nothing to send to a subagent
        chat_set_live(s_sub.live, s_sub.running);
        chat_set_send_handler(nullptr, nullptr);
        chat_set_stop_handler(nullptr, nullptr);
        return true;
    }
    chat_set_live(sess_live(s), st && running_state(st->state));
    chat_set_send_handler(on_send, nullptr);
    chat_set_stop_handler(on_stop, nullptr);
    return true;
}

void chat_session_end() {
    sess_subagent_unlock(&s_sub);       // before the parent's lock
    if (s_locked) sess_unlock_read(s_locked);
    s_locked = nullptr;
    sessui_flush();
}

// ---- empty state ---------------------------------------------------------------------------------------

static const Project* recent_project() {
    const Project* best = nullptr;
    for (u32 i = 0; i < g_projects.rows.count; ++i)
        if (!best || g_projects.rows.data[i].last_used_ms > best->last_used_ms) best = &g_projects.rows.data[i];
    return best;
}

static void centered_text(ImFont* font, f32 size, ImU32 col, const char* text, f32 y) {
    const ImVec2 wp = ImGui::GetWindowPos();
    const f32 w = ImGui::GetWindowWidth();
    const f32 tw = text_width(font, size, text, nullptr);
    ImGui::GetWindowDrawList()->AddText(font, size, ImVec2(wp.x + (w - tw) * 0.5f, y), col, text);
}

// A centered button with the given width; `primary` = filled, else the plain button style.
static bool centered_button(const char* label, f32 y, f32 w, f32 h, bool primary) {
    const ImVec2 wp = ImGui::GetWindowPos();
    ImGui::SetCursorScreenPos(ImVec2(px(wp.x + (ImGui::GetWindowWidth() - w) * 0.5f), y));
    return ui_button(label, primary ? UI_BTN_FILLED : UI_BTN_TONAL, ImVec2(w, h));
}

// Empty state: "New chat" first (no folder needed), "Add a project folder…" second, and a link-style "New session
// in <recent project>" when there is one.
void chat_empty_draw() {
    const ChatMetrics cm = chat_metrics();
    const ImVec2 wp = ImGui::GetWindowPos();
    const f32 top = wp.y + ImGui::GetWindowHeight() * 0.33f;
    const ImU32 dim = col32(g_pal.on_surface_variant);
    const Project* p = recent_project();
    centered_text(g_fonts.bold, px(cm.size * 1.35f), col32(g_pal.on_surface), p ? "No session open" : "What are we working on?", top);
    centered_text(g_fonts.regular, cm.size, dim, "Start a chat right away, or add a project folder for the agent to work in.", top + px(cm.size * 2.2f));
    const char* add = ICON_NEW_FOLDER "  Add a project folder\xE2\x80\xA6";
    const f32 bh = px(ImGui::GetFrameHeight() * 1.3f);
    const f32 bw = px(ImGui::CalcTextSize(add).x + ImGui::GetStyle().FramePadding.x * 6);
    f32 y = top + px(cm.size * 4.2f);
    if (centered_button(ICON_CHAT "  New chat", y, bw, bh, true) && !state_new_chat()) sessui_flash("Couldn't create the chat.", true);
    if (ImGui::IsItemHovered()) ui_tooltip("Ctrl+N \xE2\x80\x94 a conversation with its own scratch folder, no project needed");
    y += bh + px(cm.size * 0.6f);
    if (centered_button(add, y, bw, bh, false)) prj_pick_start();
    y += bh + px(cm.size * 1.0f);
    if (p) {
        char line[200];
        snprintf(line, sizeof(line), "New session in %s", p->name[0] ? p->name : p->id);
        const f32 tw = text_width(g_fonts.regular, cm.size, line, nullptr);
        const f32 x = wp.x + (ImGui::GetWindowWidth() - tw) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        const bool click = ImGui::InvisibleButton("##recent", ImVec2(tw, cm.line_h));
        const bool hov = ImGui::IsItemHovered();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 col = col32(hov ? g_pal.on_surface : g_pal.primary);
        dl->AddText(g_fonts.regular, cm.size, ImVec2(x, y), col, line);
        if (hov) dl->AddLine(ImVec2(x, y + cm.size * 1.1f), ImVec2(x + tw, y + cm.size * 1.1f), col);
        if (click && !state_new_session(p->id)) sessui_flash("Couldn't create the session.", true);
        y += cm.line_h;
    }
    bool err = false;
    if (const char* f = sessui_flash_text(&err)) centered_text(g_fonts.regular, cm.small, col32(err ? g_pal.error : g_pal.on_surface_variant), f, y + px(cm.size * 1.2f));
}

// ---- todo list -----------------------------------------------------------------------------------------

static const TodoList* todos() {
    if (s_locked) return sess_todos(s_locked);
    if (!demo_env("ADE_DEMO_TODOS")) return nullptr;
    static TodoList demo;
    if (!demo.count) {
        static const char* const ITEMS[] = { "Read net/http.cpp and find where errors are returned", "Add retry loop with backoff and Retry-After",
                                             "Write tests with a fake transport", "Expose the settings in the account editor" };
        for (u32 i = 0; i < 4; ++i) {
            str_copy(demo.items[i].content, sizeof(demo.items[i].content), ITEMS[i]);
            demo.items[i].status = i < 2 ? TODO_COMPLETED : i == 2 ? TODO_IN_PROGRESS : TODO_PENDING;
        }
        demo.count = 4;
    }
    return &demo;
}

static bool s_todos_open = true;

f32 chat_todos_height(f32) {
    const TodoList* t = todos();
    if (!t || !t->count) return 0.0f;
    const ChatMetrics cm = chat_metrics();
    const u32 n = t->count < TODO_MAX ? t->count : TODO_MAX;
    return px(cm.small_h * (1.0f + (s_todos_open ? (f32)n : 0.0f)) + cm.pad * 0.8f);
}

void chat_todos_draw(f32 w, f32 h) {
    const TodoList* t = todos();
    if (!t) return;
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.container), px(cm.size * 0.35f));
    const u32 n = t->count < TODO_MAX ? t->count : TODO_MAX;
    u32 done = 0;
    for (u32 i = 0; i < n; ++i) done += t->items[i].status == TODO_COMPLETED;
    const f32 x = p0.x + cm.pad;
    f32 y = p0.y + px(cm.pad * 0.4f);
    char head[64];
    snprintf(head, sizeof(head), "Todo  %u / %u", done, n);
    ImGui::SetCursorScreenPos(p0);
    if (ImGui::InvisibleButton("##todos", ImVec2(w, cm.small_h + cm.pad * 0.4f))) s_todos_open = !s_todos_open;
    const ImU32 dim = col32(g_pal.on_surface_variant);
    ui_icon(dl, ImVec2(x + px(cm.small * 0.4f), y + cm.small_h * 0.5f), s_todos_open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(cm.small * 0.7f), dim);
    dl->AddText(g_fonts.bold, cm.small, ImVec2(x + px(cm.small * 1.1f), y + px((cm.small_h - cm.small) * 0.5f)), col32(g_pal.on_surface), head);
    y += cm.small_h;
    if (s_todos_open) {
        dl->PushClipRect(p0, ImVec2(p0.x + w - cm.pad, p0.y + h), true);
        for (u32 i = 0; i < n; ++i, y += cm.small_h) {
            const TodoItem* it = &t->items[i];
            const f32 r = px(cm.small * 0.32f);
            const ImVec2 c(x + px(cm.small * 0.45f), y + cm.small_h * 0.5f);
            ImU32 text = col32(g_pal.on_surface);
            if (it->status == TODO_COMPLETED) {
                dl->AddCircleFilled(c, r, col32(g_pal.ok), 12);
                text = col32(g_pal.on_surface_variant);
            } else if (it->status == TODO_IN_PROGRESS) {
                dl->AddCircle(c, r, col32(g_pal.primary), 12, 1.5f);
                dl->AddCircleFilled(c, r * 0.45f, col32(g_pal.primary), 12);
            } else {
                dl->AddCircle(c, r, dim, 12, 1.2f);
            }
            const ImVec2 tp(x + px(cm.small * 1.3f), y + px((cm.small_h - cm.small) * 0.5f));
            dl->AddText(it->status == TODO_IN_PROGRESS ? g_fonts.bold : g_fonts.regular, cm.small, tp, text, it->content);
            if (it->status == TODO_COMPLETED) {
                const f32 tw = text_width(g_fonts.regular, cm.small, it->content, nullptr);
                dl->AddLine(ImVec2(tp.x, y + cm.small_h * 0.55f), ImVec2(tp.x + tw, y + cm.small_h * 0.55f), text);
            }
        }
        dl->PopClipRect();
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
}

// ---- status line ---------------------------------------------------------------------------------------

static SessStatus s_demo_status;

static const SessStatus* status() {
    if (s_locked) return sess_status(s_locked);
    char v[16];
    if (!demo_env("ADE_DEMO_STATUS")) return nullptr;
    GetEnvironmentVariableA("ADE_DEMO_STATUS", v, sizeof(v));
    s_demo_status = {};
    s_demo_status.usage_total = { 48200, 3900, 210000, 12000, 1200 };
    s_demo_status.ctx_used = 76000;
    s_demo_status.ctx_size = 200000;
    if (!strcmp(v, "tools")) {
        s_demo_status.state = SS_TOOLS;
        str_copy(s_demo_status.running_tool, sizeof(s_demo_status.running_tool), "shell");
        str_copy(s_demo_status.tool_output, sizeof(s_demo_status.tool_output),
                 "> ade@1.0.0 test\n> vitest run src/net\n\n \xE2\x9C\x93 src/net/retry.test.ts (3 tests) 12ms\n");
    } else if (!strcmp(v, "retry")) {
        s_demo_status.state = SS_RETRY_WAIT;
        s_demo_status.retry_at = timer_now() + 7.0;
        str_copy(s_demo_status.error, sizeof(s_demo_status.error), "529 overloaded");
    } else if (!strcmp(v, "error")) {
        s_demo_status.state = SS_ERROR;
        str_copy(s_demo_status.error, sizeof(s_demo_status.error), "HTTP 401: invalid x-api-key. Check the account's key in Accounts.");
    }
    return &s_demo_status;
}

// Last non-empty line of a tool's live output (control characters dropped).
static bool last_line(const char* s, char* out, u32 cap) {
    out[0] = 0;
    const char* end = s + strnlen(s, 4096);
    while (end > s && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) --end;
    const char* b = end;
    while (b > s && b[-1] != '\n' && b[-1] != '\r') --b;
    u32 n = 0;
    const char* p = b;
    for (; p < end && n + 1 < cap; ++p)
        if ((u8)*p >= 0x20 || *p == '\t') out[n++] = *p == '\t' ? ' ' : *p;
    if (p < end) {      // cut: drop a possibly incomplete last character
        while (n > 0 && ((u8)out[n - 1] & 0xC0) == 0x80) --n;
        if (n > 0 && ((u8)out[n - 1] & 0x80)) --n;
    }
    out[n] = 0;
    return n > 0;
}

// ---- usage: status line (API accounts), the composer's context ring and its details ----

// The session's account (null in demo mode / none).
static const Account* session_account() {
    if (!s_locked) return nullptr;
    return acct_find((const AcctTable*)&g_accounts, sess_settings(s_locked).account);
}

// Context of the session: the harness agent's report, else the last reply's input against its model's window.
static void session_context(const SessStatus* st, u64* used, u64* size) {
    *used = st->ctx_used;
    *size = st->ctx_size;
    if (*size || !s_locked) return;
    const Transcript* t = sess_transcript(s_locked);
    for (u32 i = t ? t->msgs.count : 0; i-- > 0;) {
        const Msg* m = &t->msgs.data[i];
        if (m->role != ROLE_ASSISTANT || m->provider == PROV_HARNESS) continue;
        const Usage& u = m->usage;
        if (!u.input && !u.cache_read && !u.cache_write) continue;
        ModelCaps scratch;
        const ModelCaps* c = model_caps(m->provider, tr_s(t, m->model), &scratch);
        *used = u.input + u.cache_read + u.cache_write + u.output;
        *size = c ? c->context : 0;
        return;
    }
}

// The status line's usage text ("45/50 req · 48.2k in / 3.9k out"); "" when nothing is known or the account has
// plan windows (those are in the account chip).
static void usage_line(const SessStatus* st, char* out, u32 cap) {
    out[0] = 0;
    if (!st) return;
    StatusIn in = {};
    PlanUsage plan;
    const Account* a = session_account();
    if (a && a->kind == ACCT_HARNESS && plan_usage_get(a->id, &plan)) {
        char windows[96];
        ufmt_plan_brief(&plan, windows, sizeof(windows));
        in.plan_known = windows[0] != 0;
    }
    in.session_in = st->usage_total.input + st->usage_total.cache_read + st->usage_total.cache_write;
    in.session_out = st->usage_total.output;
    in.req_remaining = st->limits.time_ms ? st->limits.req_remaining : -1;
    in.req_limit = st->limits.time_ms ? st->limits.req_limit : -1;
    in.tok_remaining = st->limits.time_ms ? st->limits.tok_remaining : -1;
    in.tok_limit = st->limits.time_ms ? st->limits.tok_limit : -1;
    ufmt_status(&in, out, cap);
}

f32 chat_status_height() {
    const SessStatus* st = status();
    bool err;
    char line[256];
    usage_line(st, line, sizeof(line));
    const bool any = sessui_flash_text(&err) || (st && (st->state != SS_IDLE || line[0]));
    return any ? px(ImGui::GetFrameHeight()) : 0.0f;
}

// Usage details: model / effort, context, plan windows, session tokens, rate limits.
static void usage_tooltip(const SessStatus* st) {
    const u64 now = tr_now_ms();
    Vec<char> tip = {};
    const Account* a = session_account();
    if (s_locked && a) {
        const SessionSettings ss = sess_settings(s_locked);
        const char* model = ss.model[0] ? ss.model : a->model;
        buf_printf(&tip, "%s", model[0] ? sessui_model_name(a->kind == ACCT_HARNESS ? (u8)PROV_HARNESS : a->provider, a->id, model) : "Model: default");
        buf_printf(&tip, " \xC2\xB7 effort %s", ss.effort == EFF_DEFAULT ? "default" : effort_id(ss.effort));
        if (a->kind == ACCT_HARNESS && st->agent_effort[0]) buf_printf(&tip, " (agent: %s)", st->agent_effort);
        buf_printf(&tip, "\n");
    }
    u64 used, size;
    session_context(st, &used, &size);
    if (size) buf_printf(&tip, "Context: %llu of %llu tokens (%.0f%%)\n", (unsigned long long)used, (unsigned long long)size, used * 100.0 / size);
    else buf_printf(&tip, "Context: not reported yet\n");
    PlanUsage plan;
    if (a && a->kind == ACCT_HARNESS && plan_usage_get(a->id, &plan)) {
        if (plan.plan[0]) buf_printf(&tip, "Plan: %s\n", plan.plan);
        for (u32 i = 0; i < plan.win_count; ++i) {
            const PlanWindow* w = &plan.win[i];
            char when[48] = "";
            if (w->resets_ms) ufmt_reset(w->resets_ms, now, when, sizeof(when));
            else str_copy(when, sizeof(when), w->resets_text);
            if (w->pct >= 0) buf_printf(&tip, "%s: %.0f%% used%s%s\n", w->label, w->pct, when[0] ? ", resets " : "", when);
        }
        if (plan.status == PLS_REJECTED) buf_printf(&tip, "Limit reached (%s)\n", plan.status_type);
        else if (plan.status == PLS_WARNING) buf_printf(&tip, "Close to the limit (%s)\n", plan.status_type);
        if (plan.windows_ms) {
            char ago[48];
            sui_relative_time(now, plan.windows_ms, ago, sizeof(ago));
            buf_printf(&tip, "Limits as of %s\n", ago);
        }
        if (plan.note[0]) buf_printf(&tip, "%s\n", plan.note);
    }
    buf_printf(&tip, "This session: %llu input, %llu cache read, %llu cache write, %llu output tokens", (unsigned long long)st->usage_total.input,
               (unsigned long long)st->usage_total.cache_read, (unsigned long long)st->usage_total.cache_write,
               (unsigned long long)st->usage_total.output);
    char rl[320];
    ratelimit_describe(&st->limits, now, rl, sizeof(rl));
    if (rl[0]) {
        buf_printf(&tip, "\nRate limits (this account): %s", rl);
        app_wake_in(1.0);       // the reset countdown
    }
    if (tip.data) ui_tooltip("%s", tip.data);
    vec_free(&tip);
}

f32 chat_context_fill() {
    const SessStatus* st = status();
    if (!st) return -1.0f;
    u64 used, size;
    session_context(st, &used, &size);
    if (!size) return 0.0f;
    return used >= size ? 1.0f : (f32)((f64)used / (f64)size);
}

void chat_usage_tooltip() {
    if (const SessStatus* st = status()) usage_tooltip(st);
}

void chat_status_draw(f32 w, f32 h) {
    const ChatMetrics cm = chat_metrics();
    const SessStatus* st = status();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 ty = p0.y + px((h - cm.small) * 0.5f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    // Right: usage of API accounts (rate limits, session tokens).
    f32 right = p0.x + w;
    char line[256];
    usage_line(st, line, sizeof(line));
    if (line[0]) {
        const f32 lw = text_width(g_fonts.regular, cm.small, line, nullptr);
        right -= lw;
        dl->AddText(g_fonts.regular, cm.small, ImVec2(right, ty), dim, line);
        ImGui::SetCursorScreenPos(ImVec2(right, p0.y));
        ImGui::InvisibleButton("##usage", ImVec2(lw, h));
        if (ImGui::IsItemHovered()) usage_tooltip(st);
        right -= cm.pad;
    }
    // Left: state, flash message or error (+ Retry).
    char text[1200];
    text[0] = 0;
    ImU32 col = dim;
    u8 badge = BADGE_NONE;
    bool retry = false, err = false;
    if (const char* f = sessui_flash_text(&err)) {
        str_copy(text, sizeof(text), f);
        col = col32(err ? g_pal.error : g_pal.on_surface_variant);
    } else if (st) {
        badge = sessui_badge_of(st->state);
        switch (st->state) {
            case SS_STREAMING:
                snprintf(text, sizeof(text), st->compacting ? "Compacting the conversation\xE2\x80\xA6" : "Responding\xE2\x80\xA6");
                break;
            case SS_TOOLS: {
                snprintf(text, sizeof(text), "Running %s\xE2\x80\xA6", st->running_tool[0] ? st->running_tool : "tools");
                char last[256];
                if (last_line(st->tool_output, last, sizeof(last))) {
                    str_append(text, sizeof(text), "  ");
                    str_append(text, sizeof(text), last);
                }
                break;
            }
            case SS_PERMISSION: snprintf(text, sizeof(text), "Waiting for your permission"); break;
            case SS_QUESTION: snprintf(text, sizeof(text), "Waiting for your answer"); break;
            case SS_RETRY_WAIT: {
                const f64 left = st->retry_at - timer_now();
                snprintf(text, sizeof(text), "%s \xE2\x80\x94 retrying in %us", st->error[0] ? st->error : "Request failed", left > 0 ? (u32)(left + 0.99) : 0);
                app_wake_in(0.25);
                break;
            }
            case SS_ERROR:
                snprintf(text, sizeof(text), "%s", st->error[0] ? st->error : "The turn failed.");
                col = col32(g_pal.error);
                retry = true;
                break;
            default: break;
        }
    }
    f32 x = p0.x;
    if (badge != BADGE_NONE) {
        sessui_draw_dot(dl, ImVec2(x + px(cm.small * 0.4f), p0.y + h * 0.5f), px(cm.small * 0.22f), badge);
        x += px(cm.small * 1.1f);
    }
    if (retry) {
        const char* label = "Retry";
        const f32 bw = px(ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2);
        right -= bw;
        ImGui::SetCursorScreenPos(ImVec2(right, p0.y));
        if (ImGui::Button(label, ImVec2(bw, h)) && s_locked) sessui_queue_retry(s_locked);
        theme_help("Run the failed turn again (your message isn't sent twice)");
        right -= cm.pad;
    }
    if (text[0]) {
        dl->PushClipRect(ImVec2(x, p0.y), ImVec2(right, p0.y + h), true);
        const char* nl = strchr(text, '\n');
        dl->AddText(g_fonts.regular, cm.small, ImVec2(x, ty), col, text, nl ? nl : nullptr);
        dl->PopClipRect();
        if (ImGui::IsMouseHoveringRect(ImVec2(x, p0.y), ImVec2(right, p0.y + h))) {
            if (st && st->state == SS_TOOLS && st->tool_output[0] && ui_begin_tooltip()) {     // the output tail
                const char* out = st->tool_output;
                const size_t len = strnlen(out, sizeof(st->tool_output));
                ImGui::PushFont(g_fonts.mono, 0.0f);
                ImGui::TextUnformatted(len > 2000 ? out + len - 2000 : out, out + len);
                ImGui::PopFont();
                ui_end_tooltip();
            } else if (nl || text_width(g_fonts.regular, cm.small, text, nullptr) > right - x) {
                ui_tooltip("%s", text);
            }
        }
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
}

// ---- no account ----------------------------------------------------------------------------------------

bool chat_composer_blocked() {
    if (!s_locked) return false;        // demo
    for (u32 i = 0; i < g_accounts.rows.count; ++i)
        if (!(g_accounts.rows.data[i].flags & AF_DISABLED)) return false;
    return true;
}

f32 chat_blocked_height() {
    const ChatMetrics cm = chat_metrics();
    return px(ImGui::GetFrameHeight() + cm.line_h + cm.pad * 2.5f);
}

void chat_blocked_draw(f32 w, f32 h) {
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 round = px(cm.size * 0.5f);
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.container), round);
    const char* msg = "Add an account to start: an API key, Sign in with ChatGPT or a Claude Code / Codex / Antigravity login.";
    dl->PushClipRect(p0, ImVec2(p0.x + w - cm.pad, p0.y + h), true);
    dl->AddText(g_fonts.regular, cm.size, ImVec2(p0.x + cm.pad, p0.y + cm.pad * 0.8f), col32(g_pal.on_surface_variant), msg);
    dl->PopClipRect();
    ImGui::SetCursorScreenPos(ImVec2(p0.x + cm.pad, p0.y + cm.pad * 0.8f + cm.line_h + cm.pad * 0.4f));
    if (ui_button(ICON_PERSON "  Add account\xE2\x80\xA6", UI_BTN_FILLED)) accounts_ui_open();
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h));
    ImGui::Dummy(ImVec2(w, 0));
}
