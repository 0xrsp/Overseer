// The "Tasks" panel: the background shells (agent/bgjobs.h) and subagents (app/subagents.h) of every open session,
// grouped by session (the shown one first), re-read each frame. Clicking a group header shows that chat; clicking a
// task opens its details below the list: timing, exit code, the full command, its folder and the output so far
// (live); clicking a subagent shows it (subs_open). The per-chat strip is app/chat_bgjobs.cpp.
#include "app/app.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "llm/transcript.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

constexpr f64 DETAIL_REFRESH_S = 0.25;      // output copies of the selected task at most this often

namespace {
struct TaskGroup {
    u32 open;                   // index in g_sessions.open
    u32 first, count;           // its rows in s_rows
    u32 sub_first, sub_count;   // its subagents in s_subs
    char title[256];
};

struct TaskSel {
    AgentSession* s;            // null = nothing selected
    char project[20], session[32];      // tell a reused session pointer apart
    u32 id;
    BgJobInfo info;
    Vec<char> command, cwd, output;
    u64 seen_bytes;             // output size of the last copy
    u8 seen_state;
    f64 copied_at;
    bool stick;                 // output view follows new lines
    f32 prev_max;               // its scroll range last frame
};
}  // namespace

static BgJobInfo s_rows[APP_SESSIONS_MAX * BGJOB_MAX];
static TaskGroup s_groups[APP_SESSIONS_MAX];
static SubItem s_subs[APP_SESSIONS_MAX * 4];     // the first few of each session (all while running)
static u32 s_sub_total;
static u32 s_group_count, s_row_count, s_running;
static TaskSel s_sel;

// ---- data ----------------------------------------------------------------------------------------------

static void collect_group(u32 i) {
    AgentSession* s = g_sessions.open[i].s;
    if (!s || s_group_count >= APP_SESSIONS_MAX) return;
    const u32 n = sess_bg_list(s, s_rows + s_row_count, BGJOB_MAX, nullptr);
    SubItem subs[SUBS_MAX];
    u32 sub_running = 0;
    u32 ns = subs_list(i, false, subs, SUBS_MAX, &sub_running);
    const u32 room = ARRAY_COUNT(s_subs) - s_sub_total;
    if (ns > room) ns = room;
    if (!n && !ns) return;
    TaskGroup* g = &s_groups[s_group_count++];
    g->open = i;
    g->first = s_row_count;
    g->count = n;
    s_row_count += n;
    g->sub_first = s_sub_total;
    g->sub_count = ns;
    for (u32 k = 0; k < ns; ++k) s_subs[s_sub_total++] = subs[k];
    s_running += sub_running;
    for (u32 k = 0; k < n; ++k) s_running += s_rows[g->first + k].state == BGJ_RUNNING;
    sess_lock_read(s);
    const SessionHeader* h = sess_header(s);
    str_copy(g->title, sizeof(g->title), h && h->title[0] ? h->title : "Untitled");
    sess_unlock_read(s);
}

// The shown session's group first, then the others in tab order.
static void collect() {
    s_group_count = s_row_count = s_running = s_sub_total = 0;
    const u32 n = g_sessions.count < APP_SESSIONS_MAX ? g_sessions.count : APP_SESSIONS_MAX;
    const i32 a = g_sessions.active;
    if (a >= 0 && (u32)a < n) collect_group((u32)a);
    for (u32 i = 0; i < n; ++i)
        if ((i32)i != a) collect_group(i);
}

static void sel_clear() {
    vec_free(&s_sel.command);
    vec_free(&s_sel.cwd);
    vec_free(&s_sel.output);
    s_sel = {};
}

// The selected task's row this frame, null when its session was closed or the task is gone.
static const BgJobInfo* sel_find() {
    if (!s_sel.s) return nullptr;
    for (u32 g = 0; g < s_group_count; ++g) {
        const OpenSession* o = &g_sessions.open[s_groups[g].open];
        if (o->s != s_sel.s || strcmp(o->project, s_sel.project) || strcmp(o->id, s_sel.session)) continue;
        for (u32 k = 0; k < s_groups[g].count; ++k)
            if (s_rows[s_groups[g].first + k].id == s_sel.id) return &s_rows[s_groups[g].first + k];
    }
    return nullptr;
}

// Copies the command / folder / output again when the output grew or the state changed (throttled). False when the
// task is gone.
static bool sel_refresh(const BgJobInfo* cur) {
    const f64 now = timer_now();
    const bool changed = cur->out_bytes != s_sel.seen_bytes || cur->state != s_sel.seen_state;
    const bool due = cur->state != s_sel.seen_state || now - s_sel.copied_at >= DETAIL_REFRESH_S;
    s_sel.info = *cur;
    if (!changed) return true;
    if (!due) {
        app_wake_in(DETAIL_REFRESH_S);
        return true;
    }
    if (!sess_bg_detail(s_sel.s, s_sel.id, &s_sel.info, &s_sel.command, &s_sel.cwd, &s_sel.output)) return false;
    s_sel.seen_bytes = s_sel.info.out_bytes;
    s_sel.seen_state = s_sel.info.state;
    s_sel.copied_at = now;
    return true;
}

static void sel_set(const OpenSession* o, const BgJobInfo* j) {
    if (s_sel.s == o->s && s_sel.id == j->id) return;
    sel_clear();
    s_sel.s = o->s;
    str_copy(s_sel.project, sizeof(s_sel.project), o->project);
    str_copy(s_sel.session, sizeof(s_sel.session), o->id);
    s_sel.id = j->id;
    s_sel.seen_bytes = ~0ull;
    s_sel.seen_state = 0xFF;
    s_sel.stick = true;
    if (!sel_refresh(j)) sel_clear();
}

static void activate_session(u32 index) {
    if (index >= g_sessions.count) return;
    const OpenSession* o = &g_sessions.open[index];
    if (!o->background) {
        g_sessions.active = (i32)index;
        return;
    }
    char project[sizeof(o->project)], id[sizeof(o->id)];
    str_copy(project, sizeof(project), o->project);
    str_copy(id, sizeof(id), o->id);
    state_open_session(project, id);        // gives the tab back
}

// ---- look (as app/chat_bgjobs.cpp) ---------------------------------------------------------------------

// "running · 1 min 5 s", "exit 0 · 3 s", "stopped · 40 s".
static void row_status(const BgJobInfo* j, char* out, u32 cap) {
    char dur[48];
    bg_fmt_duration((j->end_ms ? j->end_ms : tr_now_ms()) - j->start_ms, dur, sizeof(dur));
    if (j->state == BGJ_RUNNING) snprintf(out, cap, "running \xC2\xB7 %s", dur);
    else if (j->state == BGJ_KILLED) snprintf(out, cap, "stopped \xC2\xB7 %s", dur);
    else snprintf(out, cap, "exit %d \xC2\xB7 %s", j->exit_code, dur);
}

static ImU32 state_color(const BgJobInfo* j) {
    if (j->state == BGJ_RUNNING) return col32(g_pal.primary);
    if (j->state == BGJ_KILLED) return col32(g_pal.on_surface_variant);
    return col32(j->exit_code == 0 ? g_pal.ok : g_pal.error);
}

static void state_dot(ImDrawList* dl, ImVec2 c, f32 r, const BgJobInfo* j) {
    if (j->state == BGJ_RUNNING) sessui_draw_dot(dl, c, r, BADGE_RUNNING);
    else if (j->state == BGJ_KILLED) dl->AddCircle(c, r, state_color(j), 12, 1.2f);
    else dl->AddCircleFilled(c, r, state_color(j), 12);
}

static void time_of_day(u64 unix_ms, char* out, u32 cap) {
    const time_t t = (time_t)(unix_ms / 1000);
    struct tm lt;
    if (localtime_s(&lt, &t) == 0) strftime(out, cap, "%H:%M:%S", &lt);
    else str_copy(out, cap, "?");
}

// Lays `text` out in lines of at most `w` (broken at spaces), each centered in [x, x + w]. dl null: measures only.
// Returns the y below the last line.
static f32 centered_lines(ImDrawList* dl, ImFont* font, f32 size, ImU32 col, const char* text, f32 x, f32 w, f32 y) {
    const char* s = text;
    while (*s) {
        const char* e = s;
        for (;;) {
            const char* q = e;
            while (*q == ' ') ++q;
            while (*q && *q != ' ') ++q;
            if (e != s && text_width(font, size, s, q) > w) break;
            e = q;
            if (!*q) break;
        }
        if (dl) dl->AddText(font, size, ImVec2(px(x + (w - text_width(font, size, s, e)) * 0.5f), y), col, s, e);
        y += px(size * 1.4f);
        s = e;
        while (*s == ' ') ++s;
    }
    return y;
}

// ---- list ----------------------------------------------------------------------------------------------

static void empty_state(f32 fs) {
    static const char* TITLE = "No background tasks";
    static const char* HINT = "Shell commands agents run in the background and the subagents they start show up here, from every open chat.";
    const ImVec2 a = ImGui::GetCursorScreenPos(), av = ImGui::GetContentRegionAvail();
    const f32 small = px(fs * 0.86f), gap = px(fs * 0.4f), hx = a.x + px(av.x * 0.08f), hw = av.x - px(av.x * 0.08f) * 2;
    const f32 h = centered_lines(nullptr, g_fonts.regular, fs, 0, TITLE, a.x, av.x, 0) + gap +
                  centered_lines(nullptr, g_fonts.regular, small, 0, HINT, hx, hw, 0);
    f32 y = a.y + (av.y > h ? px((av.y - h) * 0.4f) : 0.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 dim = col32(g_pal.on_surface_variant);
    y = centered_lines(dl, g_fonts.regular, fs, dim, TITLE, a.x, av.x, y) + gap;
    centered_lines(dl, g_fonts.regular, small, dim, HINT, hx, hw, y);
}

// Session title, its project dim on the right. True when clicked.
static bool group_header(const TaskGroup* g, bool shown, f32 fs, f32 rh) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, right = a.x + w;
    const bool click = ImGui::InvisibleButton("##group", ImVec2(w > 1 ? w : 1, rh));
    const bool hov = ImGui::IsItemHovered();
    const bool tip = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip);
    if (hov) {
        if (!shown) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_hot_rect(dl, a, ImVec2(right, a.y + rh));
    }
    const f32 small = px(fs * 0.86f), ty = a.y + px((rh - small) * 0.5f), x = a.x + px(fs * 0.2f), gap = px(fs * 0.6f);
    const char* proj = state_project_name(g_sessions.open[g->open].project);
    if (!proj) proj = "";
    f32 pw = text_width(g_fonts.regular, small, proj, nullptr);
    if (pw > w * 0.4f) pw = px(w * 0.4f);
    dl->PushClipRect(ImVec2(right - pw, a.y), ImVec2(right, a.y + rh), true);
    dl->AddText(g_fonts.regular, small, ImVec2(right - pw, ty), col32(g_pal.on_surface_variant), proj);
    dl->PopClipRect();
    const f32 title_right = right - pw - gap;
    const bool cut = text_width(g_fonts.bold, small, g->title, nullptr) > title_right - x;
    dl->PushClipRect(ImVec2(x, a.y), ImVec2(title_right, a.y + rh), true);
    dl->AddText(g_fonts.bold, small, ImVec2(x, ty), col32(g_pal.on_surface), g->title);
    dl->PopClipRect();
    if (tip) {
        if (cut) ui_tooltip("%s\n%s", g->title, shown ? "The chat shown now" : "Show this chat");
        else ui_tooltip("%s", shown ? "The chat shown now" : "Show this chat");
    }
    return click;
}

// One task: state dot, description (else the command), status, Stop while running. True when clicked.
static bool task_row(AgentSession* s, const BgJobInfo* j, bool selected, f32 fs, f32 rh) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, right = a.x + w, small = px(fs * 0.86f);
    ImGui::PushID((int)j->id);
    if (selected) dl->AddRectFilled(a, ImVec2(right, a.y + rh), col32(g_pal.primary_container), px(fs * 0.2f));
    const f32 x = a.x + px(fs * 0.7f);
    state_dot(dl, ImVec2(x + px(small * 0.45f), a.y + rh * 0.5f), px(small * 0.3f), j);
    f32 bx = right - px(fs * 0.3f);
    if (j->state == BGJ_RUNNING) {
        bx = right - rh;
        ImGui::SetCursorScreenPos(ImVec2(bx, a.y));
        if (ui_icon_button("##stop", ICON_STOP, "Stop this task (ends its whole process tree)", rh)) sess_bg_stop(s, j->id);
    }
    char status[96];
    row_status(j, status, sizeof(status));
    const f32 sx = bx - text_width(g_fonts.regular, small, status, nullptr) - px(fs * 0.5f);
    const f32 ty = a.y + px((rh - small) * 0.5f);
    dl->AddText(g_fonts.regular, small, ImVec2(sx, ty), col32(g_pal.on_surface_variant), status);
    ImGui::SetCursorScreenPos(a);
    const bool click = ImGui::InvisibleButton("##row", ImVec2(sx - a.x > 1 ? sx - a.x : 1, rh));
    const bool hov = ImGui::IsItemHovered();
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (!selected) ui_hot_rect(dl, a, ImVec2(sx, a.y + rh));
    }
    const f32 tx = x + px(small * 1.4f);
    dl->PushClipRect(ImVec2(tx, a.y), ImVec2(sx - px(fs * 0.3f), a.y + rh), true);
    dl->AddText(j->description[0] ? g_fonts.regular : g_fonts.mono, small, ImVec2(tx, ty), col32(g_pal.on_surface),
                j->description[0] ? j->description : j->command);
    dl->PopClipRect();
    if (hov && ui_begin_tooltip()) {
        ImGui::PushTextWrapPos(px(fs * 36.0f));
        ImGui::TextUnformatted(j->command);
        ImGui::TextDisabled("Click for the full command and its output");
        ImGui::PopTextWrapPos();
        ui_end_tooltip();
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, rh));
    return click;
}

// One subagent: status dot, kind icon, title, status. True when clicked.
static bool sub_row(const SubItem* it, u32 k, f32 fs, f32 rh) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, right = a.x + w, small = px(fs * 0.86f);
    ImGui::PushID((int)(k + 0x10000));
    const bool click = ImGui::InvisibleButton("##sub", ImVec2(w > 1 ? w : 1, rh));
    const bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_hot_rect(dl, a, ImVec2(right, a.y + rh));
    }
    const f32 x = a.x + px(fs * 0.7f), cy = a.y + rh * 0.5f, ty = a.y + px((rh - small) * 0.5f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    if (it->badge != BADGE_NONE) sessui_draw_dot(dl, ImVec2(x + px(small * 0.45f), cy), px(small * 0.3f), it->badge);
    else ui_icon(dl, ImVec2(x + px(small * 0.45f), cy), ICON_CHECK, px(small * 0.8f), dim);
    const f32 ix = x + px(small * 1.4f);
    ui_icon(dl, ImVec2(ix + px(small * 0.45f), cy), it->kind == SUBK_CHAT ? ICON_CHAT : ICON_PEOPLE, px(small * 0.9f), dim);
    const f32 sx = right - px(fs * 0.3f) - text_width(g_fonts.regular, small, it->status, nullptr);
    dl->AddText(g_fonts.regular, small, ImVec2(sx, ty), it->failed ? col32(g_pal.error) : dim, it->status);
    const f32 tx = ix + px(small * 1.4f);
    const f32 title_right = sx - px(fs * 0.3f);
    dl->PushClipRect(ImVec2(tx, a.y), ImVec2(title_right, a.y + rh), true);
    dl->AddText(g_fonts.regular, small, ImVec2(tx, ty), col32(g_pal.on_surface), it->title);
    dl->PopClipRect();
    if (hov) {
        const char* hint = it->kind == SUBK_TASK ? "Subagent: click to see its conversation" : "Chat started by the agent: click to open it";
        if (text_width(g_fonts.regular, small, it->title, nullptr) > title_right - tx) ui_tooltip("%s \xE2\x80\x94 %s\n%s", it->title, it->status, hint);
        else ui_tooltip("%s", hint);
    }
    return click;
}

// ---- detail --------------------------------------------------------------------------------------------

// A read-only, selectable, word-wrapped mono field (the user can copy part of it), up to max_lines tall.
static void mono_field(const char* id, Vec<char>* text, f32 max_lines) {
    if (!text->data) buf_append(text, "", 0);
    if (!text->data) return;
    ImGui::PushFont(g_fonts.mono, 0.0f);
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 wrap_w = ImGui::GetContentRegionAvail().x - st.FramePadding.x * 2 - st.ScrollbarSize;
    const f32 line = ImGui::GetTextLineHeight();
    const f32 text_h = ImGui::CalcTextSize(text->data, text->data + text->count, false, wrap_w > 1 ? wrap_w : 1).y;
    const f32 h = (text_h < line * max_lines ? (text_h > line ? text_h : line) : line * max_lines) + st.FramePadding.y * 2 + 2;
    ImGui::InputTextMultiline(id, text->data, text->count + 1, ImVec2(-1, h), ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    ImGui::PopFont();
}

// "Running for 12 s (started 14:02:11)" in the state's color, Stop while running, and the close button on the
// right. False when closed.
static bool detail_header(f32 fs) {
    const BgJobInfo* j = &s_sel.info;
    char dur[48], started[16], line[200];
    bg_fmt_duration((j->end_ms ? j->end_ms : tr_now_ms()) - j->start_ms, dur, sizeof(dur));
    time_of_day(j->start_ms, started, sizeof(started));
    if (j->state == BGJ_RUNNING) snprintf(line, sizeof(line), "Running for %s (started %s)", dur, started);
    else if (j->state == BGJ_KILLED) snprintf(line, sizeof(line), "%s after %s (started %s)", j->by_user ? "Stopped by you" : "Stopped by the agent", dur, started);
    else snprintf(line, sizeof(line), "Exited with code %d after %s (started %s)", j->exit_code, dur, started);
    const f32 fh = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(p.x + ImGui::GetContentRegionAvail().x - fh, p.y));
    const bool close = ui_icon_button("##close", ICON_CLOSE, "Close the task's details", fh);
    const f32 r = px(fs * 0.28f);
    state_dot(ImGui::GetWindowDrawList(), ImVec2(p.x + r, p.y + fh * 0.5f), r, j);
    ImGui::SetCursorScreenPos(ImVec2(p.x + r * 2 + px(fs * 0.45f), p.y));
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(state_color(j)));
    ImGui::TextUnformatted(line);
    ImGui::PopStyleColor();
    if (j->state == BGJ_RUNNING) {
        ImGui::SameLine();
        if (ui_button(ICON_STOP " Stop", UI_BTN_DANGER)) sess_bg_stop(s_sel.s, j->id);
    }
    if (j->description[0]) {
        ImGui::PushFont(g_fonts.bold, 0.0f);
        ImGui::TextWrapped("%s", j->description);
        ImGui::PopFont();
    }
    return !close;
}

static bool detail_draw(f32 fs) {
    if (s_sel.info.state == BGJ_RUNNING) app_wake_in(DETAIL_REFRESH_S);     // live output
    if (!detail_header(fs)) return false;
    ImGui::Spacing();
    ImGui::TextDisabled("Command");
    mono_field("##cmd", &s_sel.command, 4.0f);
    if (s_sel.cwd.count && s_sel.cwd.data) {
        ImGui::TextDisabled("Folder");
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(s_sel.cwd.data, s_sel.cwd.data + s_sel.cwd.count);
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Output");
    ImGui::SameLine();
    if (ui_button(ICON_COPY " Copy", UI_BTN_TEXT)) ImGui::SetClipboardText(s_sel.output.data ? s_sel.output.data : "");
    if (ImGui::IsItemHovered()) ui_tooltip("Copy the output shown below");
    if (s_sel.info.out_bytes > BGJOB_LOG_CAP) {
        ImGui::SameLine();
        ImGui::TextDisabled("(earlier output dropped: the last part is kept)");
    }
    const f32 avail = ImGui::GetContentRegionAvail().y, min_h = px(fs * 5.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.container);
    const bool vis = ImGui::BeginChild("##task_out", ImVec2(0, avail > min_h ? avail : min_h), ImGuiChildFlags_AlwaysUseWindowPadding,
                                       ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PopStyleColor();
    if (vis) {
        ImGui::PushFont(g_fonts.mono, 0.0f);
        const char* o = s_sel.output.data;
        if (o && s_sel.output.count) ImGui::TextUnformatted(o, o + s_sel.output.count);
        else ImGui::TextDisabled(s_sel.info.state == BGJ_RUNNING ? "(no output yet)" : "(no output)");
        ImGui::PopFont();
        // Follow new output while scrolled to the bottom; scrolling up (wheel or bar) stops following.
        const f32 y = ImGui::GetScrollY(), max_y = ImGui::GetScrollMaxY(), eps = px(fs * 0.7f);
        if (s_sel.stick && y < s_sel.prev_max - eps) s_sel.stick = false;
        if (y >= max_y - eps) s_sel.stick = true;
        if (s_sel.stick) ImGui::SetScrollY(max_y);
        s_sel.prev_max = max_y;
    }
    ImGui::EndChild();
    return true;
}

// ---- panel ---------------------------------------------------------------------------------------------

PANEL(draw_tasks_panel, "Tasks", DOCK_RIGHT) {
    collect();
    const BgJobInfo* cur = sel_find();
    if (s_sel.s && (!cur || !sel_refresh(cur))) sel_clear();
    const f32 fs = ImGui::GetFontSize(), rh = px(ImGui::GetFrameHeight()), gap = px(fs * 0.35f);
    if (!s_group_count) {
        empty_state(fs);
        return;
    }
    if (s_running) app_wake_in(1.0);        // the elapsed times tick
    const bool detail = s_sel.s != nullptr;
    f32 list_h = 0.0f;
    for (u32 g = 0; g < s_group_count; ++g) list_h += (g ? gap : 0.0f) + rh * (f32)(1 + s_groups[g].count + s_groups[g].sub_count);
    const f32 cap = px(ImGui::GetContentRegionAvail().y * 0.4f);
    if (list_h > cap) list_h = cap;
    if (list_h < rh) list_h = rh;
    i32 activate = -1, open_sub = -1;
    u32 open_sub_session = 0;
    if (ImGui::BeginChild("##tasks_list", ImVec2(0, detail ? list_h : 0.0f), ImGuiChildFlags_None)) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
        for (u32 g = 0; g < s_group_count; ++g) {
            const TaskGroup* tg = &s_groups[g];
            const OpenSession* o = &g_sessions.open[tg->open];
            ImGui::PushID((const void*)o->s);
            if (g) ImGui::Dummy(ImVec2(0, gap));
            if (group_header(tg, (i32)tg->open == g_sessions.active, fs, rh)) activate = (i32)tg->open;
            for (u32 k = 0; k < tg->count; ++k) {
                const BgJobInfo* j = &s_rows[tg->first + k];
                if (task_row(o->s, j, s_sel.s == o->s && s_sel.id == j->id, fs, rh)) sel_set(o, j);
            }
            for (u32 k = 0; k < tg->sub_count; ++k)
                if (sub_row(&s_subs[tg->sub_first + k], k, fs, rh)) {
                    open_sub = (i32)(tg->sub_first + k);
                    open_sub_session = tg->open;
                }
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    if (s_sel.s) {
        ImGui::Separator();
        if (!detail_draw(fs)) sel_clear();
    }
    if (open_sub >= 0) {
        const SubItem it = s_subs[open_sub];
        subs_open(open_sub_session, &it);
    } else if (activate >= 0) {
        activate_session((u32)activate);
    }
}
