// Background tasks of the active session (agent/bgjobs.h, app/chat_internal.h): a strip pinned above the transcript
// under the todo list, one row per background shell (running first) with a Stop button. Clicking a row opens the
// task's window: description, the full command, its folder, timing, exit code and the output so far (live).
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "core/timer.h"
#include "llm/transcript.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

constexpr u32 BG_ROWS_VISIBLE = 5;          // more rows scroll inside the strip
constexpr f64 DETAIL_REFRESH_S = 0.25;      // output copies of the open task at most this often

namespace {
struct BgList {
    BgJobInfo rows[BGJOB_MAX];
    u32 count, running;
};

struct BgDetail {
    AgentSession* s;            // session the window belongs to (closed when another one is shown)
    u32 id;                     // 0 = no window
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

static BgList s_list;
static bool s_strip_open = true;
static BgDetail s_detail;

static void load_list() {
    s_list.count = s_list.running = 0;
    if (AgentSession* s = chat_session_current()) s_list.count = sess_bg_list(s, s_list.rows, BGJOB_MAX, nullptr);
    for (u32 i = 0; i < s_list.count; ++i) s_list.running += s_list.rows[i].state == BGJ_RUNNING;
}

static f32 row_h() { return px(ImGui::GetFrameHeight()); }

f32 chat_bgjobs_height(f32) {
    load_list();
    if (!s_list.count) return 0.0f;
    const ChatMetrics cm = chat_metrics();
    const u32 rows = s_strip_open ? (s_list.count < BG_ROWS_VISIBLE ? s_list.count : BG_ROWS_VISIBLE) : 0;
    return px(cm.small_h + row_h() * (f32)rows + cm.pad * 0.8f);
}

// "running · 1 min 5 s", "exit 0 · 3 s", "stopped · 40 s".
static void row_status(const BgJobInfo* j, char* out, u32 cap) {
    char dur[48];
    const u64 now = tr_now_ms();
    bg_fmt_duration((j->end_ms ? j->end_ms : now) - j->start_ms, dur, sizeof(dur));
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
    if (j->state == BGJ_RUNNING) {
        sessui_draw_dot(dl, c, r, BADGE_RUNNING);
    } else if (j->state == BGJ_KILLED) {
        dl->AddCircle(c, r, state_color(j), 12, 1.2f);
    } else {
        dl->AddCircleFilled(c, r, state_color(j), 12);
    }
}

static void open_detail(AgentSession* s, u32 id) {
    s_detail.s = s;
    s_detail.id = id;
    s_detail.open = true;
    s_detail.seen_bytes = ~0ull;
    s_detail.copied_at = 0.0;
    s_detail.stick = true;
}

static void draw_row(ImDrawList* dl, const BgJobInfo* j, f32 x, f32 y, f32 right) {
    const ChatMetrics cm = chat_metrics();
    const f32 rh = row_h();
    AgentSession* s = chat_session_current();
    ImGui::PushID((int)j->id);
    state_dot(dl, ImVec2(x + px(cm.small * 0.45f), y + rh * 0.5f), px(cm.small * 0.3f), j);
    f32 bx = right;
    if (j->state == BGJ_RUNNING) {
        bx = right - rh;
        ImGui::SetCursorScreenPos(ImVec2(bx, y));
        if (ui_icon_button("##stop", ICON_STOP, "Stop this task (ends its whole process tree)", rh) && s) sess_bg_stop(s, j->id);
    }
    char status[96];
    row_status(j, status, sizeof(status));
    const f32 sw = text_width(g_fonts.regular, cm.small, status, nullptr);
    const f32 sx = bx - sw - px(cm.pad * 0.6f), ty = y + px((rh - cm.small) * 0.5f);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(sx, ty), col32(g_pal.on_surface_variant), status);
    const f32 tx = x + px(cm.small * 1.4f);
    char label[300];
    if (j->description[0]) snprintf(label, sizeof(label), "%s", j->description);
    else snprintf(label, sizeof(label), "%s", j->command);
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    const bool click = ImGui::InvisibleButton("##row", ImVec2(sx - x > 1 ? sx - x : 1, rh));
    const bool hov = ImGui::IsItemHovered();
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_hot_rect(dl, ImVec2(x, y), ImVec2(sx, y + rh));
    }
    dl->PushClipRect(ImVec2(tx, y), ImVec2(sx - cm.pad * 0.5f, y + rh), true);
    dl->AddText(j->description[0] ? g_fonts.regular : g_fonts.mono, cm.small, ImVec2(tx, ty), col32(g_pal.on_surface), label);
    dl->PopClipRect();
    if (hov && ui_begin_tooltip()) {
        ImGui::PushTextWrapPos(px(cm.size * 36.0f));
        ImGui::TextUnformatted(j->command);
        ImGui::TextDisabled("Click for the full command and its output");
        ImGui::PopTextWrapPos();
        ui_end_tooltip();
    }
    if (click && s) open_detail(s, j->id);
    ImGui::PopID();
}

void chat_bgjobs_draw(f32 w, f32 h) {
    if (!s_list.count) return;
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.container), px(cm.size * 0.35f));
    const f32 x = p0.x + cm.pad;
    f32 y = p0.y + px(cm.pad * 0.4f);
    char head[96];
    const u32 done = s_list.count - s_list.running;
    if (s_list.running && done) snprintf(head, sizeof(head), "Background tasks  %u running \xC2\xB7 %u finished", s_list.running, done);
    else if (s_list.running) snprintf(head, sizeof(head), "Background tasks  %u running", s_list.running);
    else snprintf(head, sizeof(head), "Background tasks  %u finished", done);
    ImGui::SetCursorScreenPos(p0);
    if (ImGui::InvisibleButton("##bgjobs", ImVec2(w, cm.small_h + cm.pad * 0.4f))) s_strip_open = !s_strip_open;
    const ImU32 dim = col32(g_pal.on_surface_variant);
    ui_icon(dl, ImVec2(x + px(cm.small * 0.4f), y + cm.small_h * 0.5f), s_strip_open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(cm.small * 0.7f), dim);
    dl->AddText(g_fonts.bold, cm.small, ImVec2(x + px(cm.small * 1.1f), y + px((cm.small_h - cm.small) * 0.5f)), col32(g_pal.on_surface), head);
    y += cm.small_h;
    if (s_strip_open) {
        const f32 list_h = p0.y + h - px(cm.pad * 0.4f) - y;
        ImGui::SetCursorScreenPos(ImVec2(p0.x, y));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        const bool vis = ImGui::BeginChild("##bgjobs_rows", ImVec2(w, list_h > 1 ? list_h : 1), ImGuiChildFlags_None);
        ImGui::PopStyleVar();
        if (vis) {
            ImDrawList* cdl = ImGui::GetWindowDrawList();
            const f32 cy = ImGui::GetCursorScreenPos().y;
            for (u32 i = 0; i < s_list.count; ++i) draw_row(cdl, &s_list.rows[i], x, cy + row_h() * (f32)i, p0.x + w - px(cm.pad * 0.5f));
            ImGui::SetCursorScreenPos(ImVec2(p0.x, cy + row_h() * (f32)s_list.count));
            ImGui::Dummy(ImVec2(0, 0));
        }
        ImGui::EndChild();
    }
    if (s_list.running) app_wake_in(1.0);      // the elapsed times tick
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
}

// ---- task window ---------------------------------------------------------------------------------------

static void detail_close() {
    vec_free(&s_detail.command);
    vec_free(&s_detail.cwd);
    vec_free(&s_detail.output);
    s_detail = {};
}

static void detail_refresh(AgentSession* s) {
    const f64 now = timer_now();
    BgJobInfo cur = s_detail.info;
    // Cheap check first: has anything changed since the last copy?
    BgJobInfo rows[BGJOB_MAX];
    const u32 n = sess_bg_list(s, rows, BGJOB_MAX, nullptr);
    bool found = false;
    for (u32 i = 0; i < n && !found; ++i)
        if (rows[i].id == s_detail.id) {
            cur = rows[i];
            found = true;
        }
    if (!found) {           // the slot was reused for a newer task
        s_detail.open = false;
        return;
    }
    const bool changed = cur.out_bytes != s_detail.seen_bytes || cur.state != s_detail.seen_state;
    const bool due = cur.state != s_detail.seen_state || now - s_detail.copied_at >= DETAIL_REFRESH_S;
    s_detail.info = cur;
    if (!changed) return;
    if (!due) {
        app_wake_in(DETAIL_REFRESH_S);
        return;
    }
    if (!sess_bg_detail(s, s_detail.id, &s_detail.info, &s_detail.command, &s_detail.cwd, &s_detail.output)) {
        s_detail.open = false;
        return;
    }
    s_detail.seen_bytes = s_detail.info.out_bytes;
    s_detail.seen_state = s_detail.info.state;
    s_detail.copied_at = now;
}

static void time_of_day(u64 unix_ms, char* out, u32 cap) {
    const time_t t = (time_t)(unix_ms / 1000);
    struct tm lt;
    if (localtime_s(&lt, &t) == 0) strftime(out, cap, "%H:%M:%S", &lt);
    else str_copy(out, cap, "?");
}

static void detail_header(AgentSession* s) {
    const BgJobInfo* j = &s_detail.info;
    const ChatMetrics cm = chat_metrics();
    char dur[48], started[16], line[200];
    bg_fmt_duration((j->end_ms ? j->end_ms : tr_now_ms()) - j->start_ms, dur, sizeof(dur));
    time_of_day(j->start_ms, started, sizeof(started));
    if (j->state == BGJ_RUNNING) snprintf(line, sizeof(line), "Running for %s (started %s)", dur, started);
    else if (j->state == BGJ_KILLED) snprintf(line, sizeof(line), "%s after %s (started %s)", j->by_user ? "Stopped by you" : "Stopped by the agent", dur, started);
    else snprintf(line, sizeof(line), "Exited with code %d after %s (started %s)", j->exit_code, dur, started);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 r = px(cm.small * 0.32f);
    state_dot(ImGui::GetWindowDrawList(), ImVec2(p.x + r, p.y + ImGui::GetTextLineHeight() * 0.5f), r, j);
    ImGui::SetCursorScreenPos(ImVec2(p.x + r * 2 + px(cm.small * 0.5f), p.y));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(state_color(j)));
    ImGui::TextUnformatted(line);
    ImGui::PopStyleColor();
    if (j->state == BGJ_RUNNING) {
        ImGui::SameLine();
        if (ui_button(ICON_STOP " Stop", UI_BTN_DANGER)) sess_bg_stop(s, j->id);
        app_wake_in(1.0);
    }
    if (j->description[0]) {
        ImGui::PushFont(g_fonts.bold, 0.0f);
        ImGui::TextWrapped("%s", j->description);
        ImGui::PopFont();
    }
}

// A read-only, selectable, word-wrapped mono field (the user can copy part of it), up to max_lines tall.
static void mono_field(const char* id, Vec<char>* text, f32 max_lines) {
    if (!text->data) buf_append(text, "", 0);
    ImGui::PushFont(g_fonts.mono, 0.0f);
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 wrap_w = ImGui::GetContentRegionAvail().x - st.FramePadding.x * 2 - st.ScrollbarSize;
    const f32 line = ImGui::GetTextLineHeight();
    const f32 text_h = ImGui::CalcTextSize(text->data, text->data + text->count, false, wrap_w > 1 ? wrap_w : 1).y;
    const f32 h = (text_h < line * max_lines ? (text_h > line ? text_h : line) : line * max_lines) + st.FramePadding.y * 2 + 2;
    ImGui::InputTextMultiline(id, text->data, text->count + 1, ImVec2(-1, h), ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    ImGui::PopFont();
}

static void detail_window(AgentSession* s) {
    if (!s_detail.id) return;
    if (s_detail.s != s || !s) {        // another session is shown now
        detail_close();
        return;
    }
    detail_refresh(s);
    if (!s_detail.open) {
        detail_close();
        return;
    }
    if (s_detail.info.state == BGJ_RUNNING) app_wake_in(DETAIL_REFRESH_S);     // live output
    char title[96];
    snprintf(title, sizeof(title), "Background task %u###bgjob_detail", s_detail.id);
    ui_next_window_size(46.0f, 34.0f);
    if (ui_begin_dialog(title, &s_detail.open)) {
        const ChatMetrics cm = chat_metrics();
        detail_header(s);
        ImGui::Spacing();
        ImGui::TextDisabled("Command");
        mono_field("##cmd", &s_detail.command, 6.0f);
        if (s_detail.cwd.count) {
            ImGui::TextDisabled("Folder");
            ImGui::SameLine();
            ImGui::TextUnformatted(s_detail.cwd.data);
        }
        ImGui::Spacing();
        ImGui::TextDisabled("Output");
        ImGui::SameLine();
        if (ui_button(ICON_COPY " Copy", UI_BTN_TEXT)) ImGui::SetClipboardText(s_detail.output.data ? s_detail.output.data : "");
        if (ImGui::IsItemHovered()) ui_tooltip("Copy the output shown below");
        if (s_detail.info.out_bytes > BGJOB_LOG_CAP) {
            ImGui::SameLine();
            ImGui::TextDisabled("(earlier output dropped: the last part is kept)");
        }
        ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.container);
        const bool vis = ImGui::BeginChild("##bgjob_out", ImVec2(-1, -1), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PopStyleColor();
        if (vis) {
            ImGui::PushFont(g_fonts.mono, 0.0f);
            const char* o = s_detail.output.data;
            if (o && s_detail.output.count) ImGui::TextUnformatted(o, o + s_detail.output.count);
            else ImGui::TextDisabled(s_detail.info.state == BGJ_RUNNING ? "(no output yet)" : "(no output)");
            ImGui::PopFont();
            // Follow new output while scrolled to the bottom; scrolling up (wheel or bar) stops following.
            const f32 y = ImGui::GetScrollY(), max_y = ImGui::GetScrollMaxY(), eps = px(cm.line_h * 0.5f);
            if (s_detail.stick && y < s_detail.prev_max - eps) s_detail.stick = false;
            if (y >= max_y - eps) s_detail.stick = true;
            if (s_detail.stick) ImGui::SetScrollY(max_y);
            s_detail.prev_max = max_y;
        }
        ImGui::EndChild();
    }
    ImGui::End();
    if (!s_detail.open) detail_close();
}

void chat_bgjobs_windows() { detail_window(chat_session_current()); }
