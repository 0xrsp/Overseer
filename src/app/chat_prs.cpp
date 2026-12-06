// Pull requests the active session's agent opened (agent/prwatch.h, app/chat_internal.h): a strip above the
// suggested replies, one row per pull request with its CI state, an auto-fix switch and a stop button. While the
// user hasn't chosen yet, a second row asks whether failing checks should be fixed without asking.
// Dev: ADE_DEMO_PR=1 shows made-up rows when no session is open.
#include "app/chat_internal.h"
#include "app/cef_browser.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>

namespace {
struct PrList {
    PrWatch rows[PRWATCH_MAX];
    u32 count;
    bool demo;
};
}  // namespace

static PrList s_prs;

static void demo_rows() {
    PrWatch* a = &s_prs.rows[0];
    *a = {};
    a->id = 1;
    str_copy(a->ref.owner, sizeof(a->ref.owner), "acme");
    str_copy(a->ref.repo, sizeof(a->ref.repo), "widgets");
    a->ref.number = 128;
    a->phase = PRP_RUNNING;
    a->last.total = 5;
    a->last.pending = 2;
    PrWatch* b = &s_prs.rows[1];
    *b = {};
    b->id = 2;
    str_copy(b->ref.owner, sizeof(b->ref.owner), "acme");
    str_copy(b->ref.repo, sizeof(b->ref.repo), "widgets");
    b->ref.number = 127;
    b->phase = PRP_FAILED;
    b->fix = PRFIX_AUTO;
    b->last.total = 5;
    b->last.failed = 1;
    s_prs.count = 2;
    s_prs.demo = true;
}

static void load() {
    s_prs.count = 0;
    s_prs.demo = false;
    if (AgentSession* s = chat_session_current()) s_prs.count = sess_pr_list(s, s_prs.rows, PRWATCH_MAX, nullptr);
    else if (demo_env("ADE_DEMO_PR")) demo_rows();
}

static bool asks(const PrWatch* w) { return w->fix == PRFIX_UNSET && !pr_phase_ended(w->phase); }
static f32 row_h() { return px(ImGui::GetFrameHeight()); }

f32 chat_prs_height(f32) {
    load();
    if (!s_prs.count) return 0.0f;
    u32 rows = 0;
    for (u32 i = 0; i < s_prs.count; ++i) rows += asks(&s_prs.rows[i]) ? 2 : 1;
    return px(row_h() * (f32)rows + chat_metrics().pad * 0.8f);
}

static void state_dot(ImDrawList* dl, ImVec2 c, f32 r, const PrWatch* w) {
    switch (w->phase) {
    case PRP_RUNNING: sessui_draw_dot(dl, c, r, BADGE_RUNNING); break;
    case PRP_WAITING: dl->AddCircle(c, r, col32(g_pal.primary), 12, 1.2f); break;
    case PRP_PASSED:
    case PRP_MERGED: dl->AddCircleFilled(c, r, col32(g_pal.ok), 12); break;
    case PRP_FAILED: dl->AddCircleFilled(c, r, col32(g_pal.error), 12); break;
    default: dl->AddCircle(c, r, col32(g_pal.on_surface_variant), 12, 1.2f); break;
    }
}

// Small text button at (x, y) right-aligned to `right`; returns the click and moves *right left past it.
// Drawn by hand at the small text size (ui_button uses the body font). Kinds: UI_BTN_FILLED, UI_BTN_TONAL,
// UI_BTN_TEXT.
static bool small_button(const char* label, u8 kind, f32* right, f32 y, const char* tip) {
    const ChatMetrics cm = chat_metrics();
    const f32 rh = row_h(), h = px(rh * 0.8f), pad = px(cm.small * 0.7f);
    const f32 tw = text_width(g_fonts.regular, cm.small, label, nullptr);
    const f32 w = px(tw + pad * 2.0f);
    *right -= w;
    const ImVec2 a(*right, y + px((rh - h) * 0.5f)), b(a.x + w, a.y + h);
    ImGui::SetCursorScreenPos(a);
    const bool click = ImGui::InvisibleButton(label, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (tip) ui_item_tooltip("%s", tip);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 round = ImGui::GetStyle().FrameRounding;
    ImU32 fg = col32(g_pal.primary);
    if (kind == UI_BTN_FILLED) {
        dl->AddRectFilled(a, b, col32(g_pal.primary), round);
        fg = col32(g_pal.on_primary);
    } else if (kind == UI_BTN_TONAL) {
        dl->AddRectFilled(a, b, col32(g_pal.container_high), round);
        fg = col32(g_pal.on_surface);
    }
    if (hov) {
        if (kind == UI_BTN_TEXT) dl->AddLine(ImVec2(a.x + pad, b.y - px(h * 0.15f)), ImVec2(b.x - pad, b.y - px(h * 0.15f)), fg);
        else dl->AddRect(a, b, col32(g_pal.outline), round);
    }
    dl->AddText(g_fonts.regular, cm.small, ImVec2(a.x + pad, a.y + px((h - cm.small) * 0.5f)), fg, label);
    *right -= px(ImGui::GetStyle().ItemSpacing.x * 0.5f);
    return click;
}

// One pull request; returns the height used.
static f32 draw_pr(ImDrawList* dl, const PrWatch* w, f32 x, f32 y, f32 right) {
    const ChatMetrics cm = chat_metrics();
    const f32 rh = row_h();
    AgentSession* s = s_prs.demo ? nullptr : chat_session_current();
    ImGui::PushID((int)w->id);
    state_dot(dl, ImVec2(x + px(cm.small * 0.45f), y + rh * 0.5f), px(cm.small * 0.23f), w);
    f32 r = right - rh;
    ImGui::SetCursorScreenPos(ImVec2(r, y));
    const bool ended = pr_phase_ended(w->phase);
    if (ui_icon_button("##stop", ICON_CLOSE, ended ? "Remove" : "Stop watching this pull request's CI", rh) && s) sess_pr_remove(s, w->id);
    r -= px(cm.pad * 0.3f);
    if (!ended && w->fix != PRFIX_UNSET) {
        const bool on = w->fix == PRFIX_AUTO;
        if (small_button(on ? "Auto-fix on" : "Auto-fix off", UI_BTN_TEXT, &r, y,
                         on ? "Failing checks are fixed and pushed without asking you (3 rounds in a row at most). Click "
                              "to have the agent ask first."
                            : "The agent asks you before fixing failing checks. Click to have them fixed without asking.") && s)
            sess_pr_set_fix(s, w->id, on ? PRFIX_ASK : PRFIX_AUTO);
    }
    char status[160];
    prwatch_status_text(w, status, sizeof(status));
    const f32 sw = text_width(g_fonts.regular, cm.small, status, nullptr);
    const f32 sx = r - sw - px(cm.pad * 0.4f), ty = y + px((rh - cm.small) * 0.5f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(sx, ty), w->phase == PRP_FAILED ? col32(g_pal.error) : dim, status);
    if (w->error[0] && ImGui::IsMouseHoveringRect(ImVec2(sx, y), ImVec2(sx + sw, y + rh))) ui_tooltip("%s", w->error);

    char num[32], repo[180];
    snprintf(num, sizeof(num), "PR #%u", w->ref.number);
    if (w->ref.owner[0]) snprintf(repo, sizeof(repo), "  %s/%s", w->ref.owner, w->ref.repo);
    else snprintf(repo, sizeof(repo), pr_phase_ended(w->phase) ? "" : "  finding its repository\xE2\x80\xA6");
    const f32 tx = x + px(cm.small * 1.4f);
    const f32 nw = text_width(g_fonts.bold, cm.small, num, nullptr);
    ImGui::SetCursorScreenPos(ImVec2(tx, y));
    const f32 link_w = sx - tx - px(cm.pad * 0.5f);
    const bool open = ImGui::InvisibleButton("##open", ImVec2(link_w > 1 ? link_w : 1, rh));
    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_hot_rect(dl, ImVec2(tx, y), ImVec2(tx + link_w, y + rh));
        if (w->ref.url[0]) {
            if (browser_state() == BROWSER_READY)
                ui_tooltip("%s\nClick to open externally \xC2\xB7 Ctrl+click to open in Browser", w->ref.url);
            else ui_tooltip("%s\nClick to open it in your browser", w->ref.url);
        }
    }
    if (open && w->ref.url[0]) {
        if (ImGui::GetIO().KeyCtrl) ui_open_url_in_browser(w->ref.url);
        else ui_open_url(w->ref.url);
    }
    dl->PushClipRect(ImVec2(tx, y), ImVec2(tx + (link_w > 1 ? link_w : 1), y + rh), true);
    dl->AddText(g_fonts.bold, cm.small, ImVec2(tx, ty), col32(g_pal.on_surface), num);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(tx + nw, ty), dim, repo);
    dl->PopClipRect();
    f32 used = rh;

    if (asks(w)) {      // second row: the question, until the user picks
        const f32 y2 = y + rh;
        f32 r2 = right - rh - px(cm.pad * 0.3f);
        u8 pick = PRFIX_UNSET;
        if (small_button("Ask me first", UI_BTN_TONAL, &r2, y2, "When checks fail, the agent tells you what failed and asks before fixing")) pick = PRFIX_ASK;
        if (small_button("Fix automatically", UI_BTN_FILLED, &r2, y2,
                         "When checks fail, the agent fixes the cause and pushes to the pull request without asking (3 rounds in a row at most)"))
            pick = PRFIX_AUTO;
        dl->PushClipRect(ImVec2(tx, y2), ImVec2(r2, y2 + rh), true);
        dl->AddText(g_fonts.regular, cm.small, ImVec2(tx, y2 + px((rh - cm.small) * 0.5f)), col32(g_pal.on_surface), "If CI fails, fix it without asking?");
        dl->PopClipRect();
        if (pick != PRFIX_UNSET && s) sess_pr_set_fix(s, w->id, pick);
        used += rh;
    }
    ImGui::PopID();
    return used;
}

void chat_prs_draw(f32 w, f32 h) {
    if (!s_prs.count) return;
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.container), px(cm.size * 0.35f));
    const f32 x = p0.x + cm.pad, right = p0.x + w - px(cm.pad * 0.5f);
    f32 y = p0.y + px(cm.pad * 0.4f);
    for (u32 i = 0; i < s_prs.count; ++i) y += draw_pr(dl, &s_prs.rows[i], x, y, right);
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
}
