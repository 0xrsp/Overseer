// Header tasks indicator, dropdown, and floating task detail dialog (app/tasks_header.h).
// Lists background shells (agent/bgjobs.h, including harness background tasks) and subagents / workers
// (app/subagents.h) across every open session, grouped by session (active chat first). Clicking a group header
// activates that chat; clicking a background task opens its live detail dialog; clicking a subagent opens its view.
#include "app/tasks_header.h"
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
#include "zc/str.h"
#include "zc/timer.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

constexpr f64 DETAIL_REFRESH_S = 0.25;      // output copies of the selected task at most this often
constexpr u32 TASKS_BG_PER_SESS = BGJOB_MAX + 16;   // native + harness ext jobs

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
    bool open;
    BgJobInfo info;
    Vec<char> command, cwd, output;
    u64 seen_bytes;             // output size of the last copy
    u8 seen_state;
    f64 copied_at;
    bool stick;                 // output view follows new lines
    f32 prev_max;               // its scroll range last frame
};
}  // namespace

static BgJobInfo s_rows[APP_SESSIONS_MAX * TASKS_BG_PER_SESS];
static TaskGroup s_groups[APP_SESSIONS_MAX];
static SubItem s_subs[APP_SESSIONS_MAX * SUBS_MAX];
static u32 s_sub_total;
static u32 s_group_count, s_row_count, s_running, s_total;
static TaskSel s_sel;
static bool s_dd_open;

static f32 S(f32 v) { return px(v * theme_scale()); }

// ---- data ----------------------------------------------------------------------------------------------

static void collect_group(u32 i) {
    AgentSession* s = g_sessions.open[i].s;
    if (!s || s_group_count >= APP_SESSIONS_MAX) return;
    const u32 bg_room = (u32)ARRAY_COUNT(s_rows) - s_row_count;
    const u32 bg_cap = bg_room < TASKS_BG_PER_SESS ? bg_room : TASKS_BG_PER_SESS;
    const u32 n = bg_cap ? sess_bg_list(s, s_rows + s_row_count, bg_cap, nullptr) : 0;
    SubItem subs[SUBS_MAX];
    const u32 ns_all = subs_list(i, false, subs, SUBS_MAX, nullptr);
    const u32 sub_room = (u32)ARRAY_COUNT(s_subs) - s_sub_total;
    const u32 ns = ns_all < sub_room ? ns_all : sub_room;
    if (!n && !ns) return;
    TaskGroup* g = &s_groups[s_group_count++];
    g->open = i;
    g->first = s_row_count;
    g->count = n;
    s_row_count += n;
    g->sub_first = s_sub_total;
    g->sub_count = ns;
    for (u32 k = 0; k < ns; ++k) {
        s_subs[s_sub_total++] = subs[k];
        if (subs[k].running) ++s_running;
    }
    for (u32 k = 0; k < n; ++k)
        if (s_rows[g->first + k].state == BGJ_RUNNING) ++s_running;
    s_total += n + ns;
    sess_lock_read(s);
    const SessionHeader* h = sess_header(s);
    str_copy(g->title, sizeof(g->title), h && h->title[0] ? h->title : "Untitled");
    sess_unlock_read(s);
}

// The shown session's group first, then the others in tab order.
static void collect() {
    s_group_count = s_row_count = s_running = s_sub_total = s_total = 0;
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

// Copies the command / folder / output again when the output grew, the state changed, or an external task is live.
static bool sel_refresh(const BgJobInfo* cur) {
    const f64 now = timer_now();
    const bool ext_live = cur->external && cur->state == BGJ_RUNNING;
    const bool changed = ext_live || cur->out_bytes != s_sel.seen_bytes || cur->state != s_sel.seen_state;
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
    if (s_sel.s == o->s && s_sel.id == j->id && s_sel.open) return;
    sel_clear();
    s_sel.s = o->s;
    str_copy(s_sel.project, sizeof(s_sel.project), o->project);
    str_copy(s_sel.session, sizeof(s_sel.session), o->id);
    s_sel.id = j->id;
    s_sel.open = true;
    s_sel.seen_bytes = ~0ull;
    s_sel.seen_state = 0xFF;
    s_sel.stick = true;
    if (!sel_refresh(j)) sel_clear();
}

void tasks_open_detail(AgentSession* s, u32 id) {
    if (!s || !id) return;
    for (u32 i = 0; i < g_sessions.count; ++i) {
        const OpenSession* o = &g_sessions.open[i];
        if (o->s != s) continue;
        BgJobInfo rows[TASKS_BG_PER_SESS];
        const u32 n = sess_bg_list(s, rows, TASKS_BG_PER_SESS, nullptr);
        for (u32 k = 0; k < n; ++k)
            if (rows[k].id == id) {
                sel_set(o, &rows[k]);
                return;
            }
        return;
    }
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

// ---- formatting & visuals ------------------------------------------------------------------------------

static u64 safe_elapsed(const BgJobInfo* j) {
    const u64 end = j->end_ms ? j->end_ms : tr_now_ms();
    return end > j->start_ms && j->start_ms ? end - j->start_ms : 0;
}

// "running · 1 min 5 s", "exit 0 · 3 s", "stopped · 40 s".
static void row_status(const BgJobInfo* j, char* out, u32 cap) {
    char dur[48];
    bg_fmt_duration(safe_elapsed(j), dur, sizeof(dur));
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

// ---- dropdown list rows --------------------------------------------------------------------------------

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
    const f32 small = px(fs * 0.86f), ty = a.y + px((rh - small) * 0.5f), x = a.x + px(fs * 0.25f), gap = px(fs * 0.6f);
    const char* proj = state_project_name(g_sessions.open[g->open].project);
    if (!proj) proj = "";
    f32 pw = text_width(g_fonts.regular, small, proj, nullptr);
    if (pw > w * 0.38f) pw = px(w * 0.38f);
    dl->PushClipRect(ImVec2(right - pw - px(fs * 0.25f), a.y), ImVec2(right - px(fs * 0.25f), a.y + rh), true);
    dl->AddText(g_fonts.regular, small, ImVec2(right - pw - px(fs * 0.25f), ty), col32(g_pal.on_surface_variant), proj);
    dl->PopClipRect();
    const f32 title_right = right - pw - gap - px(fs * 0.25f);
    const bool cut = text_width(g_fonts.bold, small, g->title, nullptr) > title_right - x;
    dl->PushClipRect(ImVec2(x, a.y), ImVec2(title_right > x ? title_right : x, a.y + rh), true);
    dl->AddText(g_fonts.bold, small, ImVec2(x, ty), col32(g_pal.on_surface), g->title);
    dl->PopClipRect();
    if (tip) {
        if (cut) ui_tooltip("%s\n%s", g->title, shown ? "The chat shown now" : "Show this chat");
        else ui_tooltip("%s", shown ? "The chat shown now" : "Show this chat");
    }
    return click;
}

static bool task_row(AgentSession* s, const BgJobInfo* j, bool selected, f32 fs, f32 rh) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, right = a.x + w, small = px(fs * 0.86f);
    ImGui::PushID((int)j->id);
    if (selected) dl->AddRectFilled(a, ImVec2(right, a.y + rh), col32(g_pal.primary_container), px(fs * 0.2f));
    const f32 x = a.x + px(fs * 0.7f);
    state_dot(dl, ImVec2(x + px(small * 0.45f), a.y + rh * 0.5f), px(small * 0.3f), j);
    f32 bx = right - px(fs * 0.3f);
    if (j->state == BGJ_RUNNING && !j->external) {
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
    dl->PushClipRect(ImVec2(tx, a.y), ImVec2(sx - px(fs * 0.3f) > tx ? sx - px(fs * 0.3f) : tx, a.y + rh), true);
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
    const f32 sx = right - px(fs * 0.3f) - text_width(g_fonts.regular, small, it->status, nullptr);
    dl->AddText(g_fonts.regular, small, ImVec2(sx, ty), it->failed ? col32(g_pal.error) : dim, it->status);
    const f32 tx = x + px(small * 1.4f);
    const f32 title_right = sx - px(fs * 0.3f);
    dl->PushClipRect(ImVec2(tx, a.y), ImVec2(title_right > tx ? title_right : tx, a.y + rh), true);
    dl->AddText(g_fonts.regular, small, ImVec2(tx, ty), col32(g_pal.on_surface), it->title);
    dl->PopClipRect();
    if (hov) {
        const char* hint = it->kind == SUBK_TASK ? "Subagent: click to see its conversation" : "Chat started by the agent: click to open it";
        if (text_width(g_fonts.regular, small, it->title, nullptr) > title_right - tx) ui_tooltip("%s \xE2\x80\x94 %s\n%s", it->title, it->status, hint);
        else ui_tooltip("%s", hint);
    }
    return click;
}

// ---- header button & dropdown --------------------------------------------------------------------------

f32 tasks_header_draw(f32 right_x, f32 th, ImRect* out_rect) {
    collect();
    if (s_running) app_wake_in(1.0);        // keep running indicator pulsing & timers ticking

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 small = px(fs * 0.88f);
    const bool active_win = app_window_active();

    char label[64];
    if (s_running) snprintf(label, sizeof(label), "%u task%s running", s_running, s_running == 1 ? "" : "s");
    else if (s_total) snprintf(label, sizeof(label), "%u task%s", s_total, s_total == 1 ? "" : "s");
    else str_copy(label, sizeof(label), "Tasks");

    ImFont* font = s_running ? g_fonts.bold : g_fonts.regular;
    const f32 lw = text_width(font, small, label, nullptr);
    const f32 pad_x = S(9.0f), icon_w = px(small * 0.85f), gap = S(6.0f), chev_w = px(small * 0.65f);
    const f32 bw = px(pad_x + icon_w + gap + lw + S(5.0f) + chev_w + pad_x);
    const f32 bh = px(th - S(10.0f));
    const f32 by = px((th - bh) * 0.5f);
    const ImRect r(right_x - S(8.0f) - bw, by, right_x - S(8.0f), by + bh);
    if (out_rect) *out_rect = r;

    ImGui::SetCursorScreenPos(r.Min);
    const bool was_open = s_dd_open;
    const bool clicked = ImGui::InvisibleButton("##header_tasks", r.GetSize(), ImGuiButtonFlags_PressedOnClick);
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool open = ImGui::IsPopupOpen("##tasks_dropdown");
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    const f32 round = ImGui::GetStyle().FrameRounding;
    if (s_running) {
        const f32 bg_a = held ? 1.0f : (hov || open) ? 0.96f : 0.78f;
        dl->AddRectFilled(r.Min, r.Max, col32(g_pal.primary_container, bg_a), round);
        dl->AddRect(r.Min, r.Max, col32(g_pal.primary, open ? 0.55f : 0.28f), round, 1.0f);
    } else if (hov || open || held) {
        dl->AddRectFilled(r.Min, r.Max, col32(g_pal.on_surface, held ? 0.12f : open ? 0.10f : 0.07f), round);
    } else if (s_total) {
        dl->AddRectFilled(r.Min, r.Max, col32(g_pal.on_surface, 0.04f), round);
    }

    const f32 cy = r.Min.y + bh * 0.5f;
    const ImVec2 ic(r.Min.x + pad_x + icon_w * 0.5f, cy);
    const ImU32 ink = s_running ? col32(g_pal.on_primary_container, active_win ? 1.0f : 0.7f)
                                : col32(s_total ? g_pal.on_surface : g_pal.on_surface_variant, active_win ? 0.85f : 0.5f);
    if (s_running) sessui_draw_dot(dl, ic, px(small * 0.28f), BADGE_RUNNING);
    else ui_icon(dl, ic, ICON_LIST, px(small * 0.85f), ink);

    const f32 tx = r.Min.x + pad_x + icon_w + gap;
    const f32 ty = r.Min.y + px((bh - small) * 0.5f) - 1.0f;
    dl->AddText(font, small, ImVec2(tx, ty), ink, label);
    ui_icon(dl, ImVec2(r.Max.x - pad_x - chev_w * 0.5f, cy), open ? ICON_CHEVRON_UP : ICON_CHEVRON_DOWN, px(small * 0.65f), ink);

    if (hov && !open) {
        if (s_running) ui_tooltip("%u running across open chats \xE2\x80\x94 click to inspect", s_running);
        else if (s_total) ui_tooltip("%u task%s \xE2\x80\x94 click to view", s_total, s_total == 1 ? "" : "s");
        else ui_tooltip("Background tasks and subagents across open chats");
    }

    if (clicked) {
        if (!was_open) ImGui::OpenPopup("##tasks_dropdown");
    }

    // Dropdown anchored to the right edge of the header button, just below the title bar.
    const ImVec2 vp = ImGui::GetMainViewport()->WorkSize;
    f32 dd_w = px(fs * 28.0f);
    if (dd_w > vp.x - S(24.0f)) dd_w = vp.x - S(24.0f);
    if (dd_w < S(240.0f)) dd_w = S(240.0f);
    ImGui::SetNextWindowPos(ImVec2(r.Max.x, th + S(2.0f)), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(dd_w, 0.0f), ImVec2(dd_w, px(vp.y * 0.65f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10.0f), S(8.0f)));
    s_dd_open = false;
    if (ImGui::BeginPopup("##tasks_dropdown", ImGuiWindowFlags_AlwaysAutoResize)) {
        s_dd_open = true;
        const f32 rh = px(ImGui::GetFrameHeight()), group_gap = px(fs * 0.35f);
        // Header row inside dropdown.
        ImGui::PushFont(g_fonts.bold, 0.0f);
        ImGui::TextUnformatted("Tasks");
        ImGui::PopFont();
        char summary[64] = "";
        const u32 finished = s_total > s_running ? s_total - s_running : 0;
        if (s_running && finished) snprintf(summary, sizeof(summary), "%u running \xC2\xB7 %u finished", s_running, finished);
        else if (s_running) snprintf(summary, sizeof(summary), "%u running", s_running);
        else if (finished) snprintf(summary, sizeof(summary), "%u finished", finished);
        if (summary[0]) {
            const f32 sw = ImGui::CalcTextSize(summary).x;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - sw);
            ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
            ImGui::TextUnformatted(summary);
            ImGui::PopStyleColor();
        }
        ImGui::Separator();

        i32 activate = -1, open_sub = -1;
        u32 open_sub_session = 0;
        const OpenSession* open_task_sess = nullptr;
        BgJobInfo open_task_job = {};
        bool close_dd = false;

        if (!s_group_count) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
            ImGui::TextWrapped("No running tasks or subagents. Background commands and subagents from every open chat show up here.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
        } else {
            f32 content_h = 0.0f;
            for (u32 g = 0; g < s_group_count; ++g)
                content_h += (g ? group_gap : 0.0f) + rh * (f32)(1 + s_groups[g].count + s_groups[g].sub_count);
            const f32 max_list = px(vp.y * 0.52f);
            const f32 list_h = content_h > max_list ? max_list : content_h;
            if (ImGui::BeginChild("##tasks_dd_list", ImVec2(0.0f, list_h > rh ? list_h : rh), ImGuiChildFlags_None)) {
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
                for (u32 g = 0; g < s_group_count; ++g) {
                    const TaskGroup* tg = &s_groups[g];
                    const OpenSession* o = &g_sessions.open[tg->open];
                    ImGui::PushID((const void*)o->s);
                    if (g) ImGui::Dummy(ImVec2(0, group_gap));
                    if (group_header(tg, (i32)tg->open == g_sessions.active, fs, rh)) {
                        activate = (i32)tg->open;
                        close_dd = true;
                    }
                    for (u32 k = 0; k < tg->count; ++k) {
                        const BgJobInfo* j = &s_rows[tg->first + k];
                        if (task_row(o->s, j, s_sel.open && s_sel.s == o->s && s_sel.id == j->id, fs, rh)) {
                            open_task_sess = o;
                            open_task_job = *j;
                            close_dd = true;
                        }
                    }
                    for (u32 k = 0; k < tg->sub_count; ++k) {
                        if (sub_row(&s_subs[tg->sub_first + k], k, fs, rh)) {
                            open_sub = (i32)(tg->sub_first + k);
                            open_sub_session = tg->open;
                            close_dd = true;
                        }
                    }
                    ImGui::PopID();
                }
                ImGui::PopStyleVar();
            }
            ImGui::EndChild();
        }
        if (close_dd) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();

        if (open_task_sess) {
            sel_set(open_task_sess, &open_task_job);
        } else if (open_sub >= 0) {
            const SubItem it = s_subs[open_sub];
            subs_open(open_sub_session, &it);
        } else if (activate >= 0) {
            activate_session((u32)activate);
        }
    }
    ImGui::PopStyleVar();
    return r.Min.x;
}

// ---- floating task detail dialog -----------------------------------------------------------------------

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

static void detail_header(f32 fs) {
    const BgJobInfo* j = &s_sel.info;
    char dur[48], started[16], line[200];
    bg_fmt_duration(safe_elapsed(j), dur, sizeof(dur));
    time_of_day(j->start_ms, started, sizeof(started));
    if (j->state == BGJ_RUNNING) snprintf(line, sizeof(line), "Running for %s (started %s)", dur, started);
    else if (j->state == BGJ_KILLED) snprintf(line, sizeof(line), "%s after %s (started %s)", j->by_user ? "Stopped by you" : "Stopped by the agent", dur, started);
    else snprintf(line, sizeof(line), "Exited with code %d after %s (started %s)", j->exit_code, dur, started);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 r = px(fs * 0.28f);
    state_dot(ImGui::GetWindowDrawList(), ImVec2(p.x + r, p.y + ImGui::GetTextLineHeight() * 0.5f), r, j);
    ImGui::SetCursorScreenPos(ImVec2(p.x + r * 2 + px(fs * 0.45f), p.y));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(state_color(j)));
    ImGui::TextUnformatted(line);
    ImGui::PopStyleColor();
    if (j->state == BGJ_RUNNING && !j->external) {
        ImGui::SameLine();
        if (ui_button(ICON_STOP " Stop", UI_BTN_DANGER)) sess_bg_stop(s_sel.s, j->id);
    }
    if (j->description[0]) {
        ImGui::PushFont(g_fonts.bold, 0.0f);
        ImGui::TextWrapped("%s", j->description);
        ImGui::PopFont();
    }
}

APP_HOOK(tasks_detail_dialog, HOOK_FRAME) {
    if (!s_sel.open || !s_sel.s) return;
    const BgJobInfo* cur = sel_find();
    if (!cur || !sel_refresh(cur)) {
        sel_clear();
        return;
    }
    if (s_sel.info.state == BGJ_RUNNING) app_wake_in(DETAIL_REFRESH_S);
    const f32 fs = ImGui::GetFontSize();
    char title[160];
    if (s_sel.info.description[0]) snprintf(title, sizeof(title), "%.96s###task_detail", s_sel.info.description);
    else snprintf(title, sizeof(title), "Background task %u###task_detail", s_sel.id);
    ui_next_window_size(46.0f, 34.0f);
    if (ui_begin_dialog(title, &s_sel.open)) {
        detail_header(fs);
        ImGui::Spacing();
        ImGui::TextDisabled("Command");
        mono_field("##cmd", &s_sel.command, 6.0f);
        if (s_sel.cwd.count && s_sel.cwd.data && s_sel.cwd.data[0]) {
            ImGui::TextDisabled("Folder");
            ImGui::SameLine();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(s_sel.cwd.data);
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
        ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.container);
        const bool vis = ImGui::BeginChild("##task_out", ImVec2(-1, -1), ImGuiChildFlags_AlwaysUseWindowPadding,
                                           ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PopStyleColor();
        if (vis) {
            ImGui::PushFont(g_fonts.mono, 0.0f);
            const char* o = s_sel.output.data;
            if (o && s_sel.output.count && o[0]) ImGui::TextUnformatted(o);
            else ImGui::TextDisabled(s_sel.info.state == BGJ_RUNNING ? "(no output yet)" : "(no output)");
            ImGui::PopFont();
            const f32 y = ImGui::GetScrollY(), max_y = ImGui::GetScrollMaxY(), eps = px(fs * 0.7f);
            if (s_sel.stick && y < s_sel.prev_max - eps) s_sel.stick = false;
            if (y >= max_y - eps) s_sel.stick = true;
            if (s_sel.stick) ImGui::SetScrollY(max_y);
            s_sel.prev_max = max_y;
        }
        ImGui::EndChild();
    }
    ImGui::End();
    if (!s_sel.open) sel_clear();
}

APP_HOOK(tasks_shutdown, HOOK_SHUTDOWN) { sel_clear(); }
