// Background tasks of the active session (agent/bgjobs.h, app/chat_internal.h): a strip pinned above the transcript
// under the todo list, one row per background shell (running first) with a Stop button. Clicking a row opens the
// task's window: description, the full command, its folder, timing, exit code and the output so far (live).
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/tasks_header.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "llm/transcript.h"
#include <stdio.h>
#include <string.h>

constexpr u32 BG_ROWS_VISIBLE = 5;          // more rows scroll inside the strip
constexpr u32 BG_LIST_CAP = BGJOB_MAX + 16;

namespace {
struct BgList {
    BgJobInfo rows[BG_LIST_CAP];
    u32 count, running;
};
}  // namespace

static BgList s_list;
static bool s_strip_open = true;

static void load_list() {
    s_list.count = s_list.running = 0;
    if (AgentSession* s = chat_session_current()) s_list.count = sess_bg_list(s, s_list.rows, BG_LIST_CAP, nullptr);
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
    const u64 end = j->end_ms ? j->end_ms : tr_now_ms();
    bg_fmt_duration(end > j->start_ms && j->start_ms ? end - j->start_ms : 0, dur, sizeof(dur));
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

static void draw_row(ImDrawList* dl, const BgJobInfo* j, f32 x, f32 y, f32 right) {
    const ChatMetrics cm = chat_metrics();
    const f32 rh = row_h();
    AgentSession* s = chat_session_current();
    ImGui::PushID((int)j->id);
    state_dot(dl, ImVec2(x + px(cm.small * 0.45f), y + rh * 0.5f), px(cm.small * 0.23f), j);
    f32 bx = right;
    if (j->state == BGJ_RUNNING && !j->external) {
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
    if (click && s) tasks_open_detail(s, j->id);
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
