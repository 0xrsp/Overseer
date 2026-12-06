// Subagents under an open chat's row in the Projects panel (app/projects_panel.h): a fold chevron in the row's left
// margin and one indented row per subagent (status dot or check, title, status) beside a tree guide line. Unfolded
// by default while one is running, so finished work folds away by itself; a click on the chevron fixes the state.
#include "app/projects_panel.h"
#include "app/app.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "imgui.h"
#include <string.h>

namespace {
struct FoldPick {               // the user's choice for one chat (else: unfolded while running)
    AgentSession* s;
    char id[32];
    bool open;
};
constexpr u32 FOLD_PICKS_MAX = 64;
}  // namespace

static FoldPick s_picks[FOLD_PICKS_MAX];
static u32 s_pick_count;
static SubItem s_items[SUBS_MAX];       // the row being drawn: filled by prj_subs_toggle, drawn by prj_subs_rows
static u32 s_count;

static FoldPick* find_pick(const OpenSession* os) {
    for (u32 i = 0; i < s_pick_count; ++i)
        if (s_picks[i].s == os->s && !strcmp(s_picks[i].id, os->id)) return &s_picks[i];
    return nullptr;
}

static void set_pick(const OpenSession* os, bool open) {
    FoldPick* p = find_pick(os);
    if (!p) p = s_pick_count < FOLD_PICKS_MAX ? &s_picks[s_pick_count++] : &s_picks[FOLD_PICKS_MAX - 1];
    p->s = os->s;
    str_copy(p->id, sizeof(p->id), os->id);
    p->open = open;
}

bool prj_subs_toggle(u32 open_index, f32 ax, f32 ay, f32 row_h) {
    if (open_index >= g_sessions.count) return false;
    u32 running = 0;
    s_count = subs_list(open_index, false, s_items, SUBS_MAX, &running);
    if (!s_count) return false;
    const OpenSession* os = &g_sessions.open[open_index];
    const FoldPick* pick = find_pick(os);
    const bool open = pick ? pick->open : running > 0;
    const f32 fs = ImGui::GetFontSize();
    const f32 bw = px(fs * 1.1f);
    ImGui::SetCursorScreenPos(ImVec2(ax, ay));
    if (ImGui::InvisibleButton("##subs_fold", ImVec2(bw, row_h))) set_pick(os, !open);
    const bool hov = ImGui::IsItemHovered();
    if (hov) ui_tooltip("%s %u subagent%s", open ? "Hide" : "Show", s_count, s_count == 1 ? "" : "s");
    const ImU32 col = col32(hov ? g_pal.on_surface : g_pal.on_surface_variant);
    ui_icon(ImGui::GetWindowDrawList(), ImVec2(ax + bw * 0.5f, ay + row_h * 0.5f), open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(fs * 0.55f), col);
    return open;
}

static bool is_shown(const SubItem* it) {
    AgentSession* active = state_active_session();
    if (it->kind == SUBK_CHAT) {
        const i32 i = sessui_find_open(it->project, it->id);
        return i >= 0 && i == g_sessions.active;
    }
    const char* call = subview_call(active);
    return call && !strcmp(call, it->call_id);
}

void prj_subs_rows(u32 open_index) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 fs = ImGui::GetFontSize(), sf = px(fs * 0.86f);
    const f32 h = px(ImGui::GetFrameHeight() * 0.92f);
    const f32 step = h + st.ItemSpacing.y * 0.15f;
    if (s_count) {
        const ImVec2 top = ImGui::GetCursorScreenPos();
        const f32 gx = top.x + px(fs * 1.65f);
        const f32 y0 = top.y + px(fs * 0.1f);
        const f32 y1 = top.y + step * (f32)(s_count - 1) + h - px(fs * 0.2f);
        dl->AddLine(ImVec2(gx, y0), ImVec2(gx, y1), col32(g_pal.outline_variant), 1.0f);
    }
    i32 clicked = -1;
    for (u32 i = 0; i < s_count; ++i) {
        const SubItem* it = &s_items[i];
        const ImVec2 a = ImGui::GetCursorScreenPos();
        const f32 w = ImGui::GetContentRegionAvail().x;
        ImGui::PushID((int)i);
        if (ImGui::InvisibleButton("##sub", ImVec2(w, h))) clicked = (i32)i;
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hov) ui_tooltip("%s \xE2\x80\x94 %s\n%s", it->title, it->status, it->kind == SUBK_TASK ? "Click to see its conversation" : "Click to open this chat");
        const ImVec2 pill(a.x + px(fs * 2.1f), a.y), b(a.x + w, a.y + h);
        const bool shown = is_shown(it);
        if (shown) dl->AddRectFilled(pill, b, col32(g_pal.primary_container), st.FrameRounding);
        else if (hov) ui_hot_rect(dl, pill, b);
        const f32 cy = a.y + h * 0.5f;
        const ImU32 dim = col32(g_pal.on_surface_variant);
        if (it->badge != BADGE_NONE) sessui_draw_dot(dl, ImVec2(a.x + px(fs * 2.6f), cy), px(fs * 0.16f), it->badge);
        else ui_icon(dl, ImVec2(a.x + px(fs * 2.6f), cy), ICON_CHECK, px(fs * 0.6f), dim);
        // Running: the elapsed time (a chat: its state); finished: nothing (the check says it), unless it failed.
        const char* tail = it->failed ? "failed" : !it->running ? "" : it->elapsed[0] ? it->elapsed : it->status;
        const f32 tw = tail[0] ? text_width(g_fonts.regular, sf, tail, nullptr) : 0.0f;
        const f32 tx = b.x - tw - px(fs * 0.4f);
        if (it->running) app_wake_in(1.0);      // the elapsed time ticks
        if (tail[0]) dl->AddText(g_fonts.regular, sf, ImVec2(tx, a.y + px((h - sf) * 0.5f)), it->failed ? col32(g_pal.error) : dim, tail);
        const f32 x = a.x + px(fs * 3.3f);
        dl->PushClipRect(ImVec2(x, a.y), ImVec2(tx - px(fs * 0.4f), b.y), true);
        const ImU32 tc = shown ? col32(g_pal.on_primary_container) : it->running ? col32(g_pal.on_surface) : dim;
        dl->AddText(g_fonts.regular, sf, ImVec2(x, a.y + px((h - sf) * 0.5f)), tc, it->title);
        dl->PopClipRect();
        ImGui::SetCursorScreenPos(a);
        ImGui::Dummy(ImVec2(w, step));
    }
    if (clicked >= 0) {
        const SubItem it = s_items[clicked];        // subs_open may change g_sessions (a chat's tab)
        subs_open(open_index, &it);
    }
}
