// Tab strip of the open sessions at the top of the Chat panel (app/chat_internal.h): state dot, title, close
// button; click selects, middle click closes (state_close_tab: a running turn goes on without a tab), "+" starts a
// session in the active session's project (a chat when the active session is one).
#include "app/chat_internal.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/notify.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <string.h>

namespace {
struct TabInfo {
    char title[256];
    u8 badge;
    bool attention;
};
}  // namespace

static void read_tab(u32 i, TabInfo* out) {
    AgentSession* s = g_sessions.open[i].s;
    sess_lock_read(s);
    const SessionHeader* h = sess_header(s);
    str_copy(out->title, sizeof(out->title), h && h->title[0] ? h->title : "Untitled");
    const SessStatus* st = sess_status(s);
    out->badge = st ? sessui_badge_of(st->state) : (u8)BADGE_NONE;
    sess_unlock_read(s);
    out->attention = notify_attention(s);
}

// Draws text cut with an ellipsis to fit max_w. True when cut.
static bool text_ellipsis(ImDrawList* dl, ImFont* font, f32 size, ImVec2 at, ImU32 col, const char* s, f32 max_w) {
    const char* end = s + strlen(s);
    if (text_width(font, size, s, end) <= max_w) {
        dl->AddText(font, size, at, col, s, end);
        return false;
    }
    const f32 ell = text_width(font, size, "\xE2\x80\xA6", nullptr);
    ImFontBaked* bk = font->GetFontBaked(size);
    const char* p = s;
    f32 acc = 0.0f;
    while (p < end) {
        unsigned c;
        int k = ImTextCharFromUtf8(&c, p, end);
        if (k < 1) k = 1;
        const f32 adv = bk->GetCharAdvance((ImWchar)c);
        if (acc + adv > max_w - ell) break;
        acc += adv;
        p += k;
    }
    dl->AddText(font, size, at, col, s, p);
    dl->AddText(font, size, ImVec2(at.x + acc, at.y), col, "\xE2\x80\xA6");
    return true;
}

void chat_tabs_draw() {
    u32 tabs[APP_SESSIONS_MAX], tab_count = 0;     // indices into g_sessions.open of the sessions with a tab
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (!g_sessions.open[i].background) tabs[tab_count++] = i;
    if (!tab_count) {               // no header: keep the content off the card's top edge
        ImGui::Dummy(ImVec2(0, px(ImGui::GetFontSize() * 0.6f)));
        return;
    }
    const ChatMetrics cm = chat_metrics();
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 h = px(ImGui::GetFontSize() * 2.6f);         // same height as the side card's tab header
    const f32 plus_w = px(ImGui::GetFrameHeight() + 4);
    const f32 avail = ImGui::GetContentRegionAvail().x - plus_w - st.ItemSpacing.x;
    const f32 max_w = px(cm.size * 15.0f), min_w = px(cm.size * 5.0f);
    f32 tab_w = avail / (f32)tab_count;
    tab_w = tab_w > max_w ? max_w : tab_w < min_w ? min_w : tab_w;
    i32 close = -1, select = -1;
    const f32 wx = ImGui::GetWindowPos().x;     // the header line spans the whole card
    dl->AddLine(ImVec2(wx, p0.y + h), ImVec2(wx + ImGui::GetWindowWidth(), p0.y + h), col32(g_pal.outline_variant));
    dl->PushClipRect(p0, ImVec2(p0.x + avail, p0.y + h + 1), true);
    for (u32 t = 0; t < tab_count; ++t) {
        const u32 i = tabs[t];
        TabInfo info;
        read_tab(i, &info);
        const ImVec2 a(px(p0.x + tab_w * (f32)t), p0.y), b(px(p0.x + tab_w * (f32)(t + 1)) - 1, p0.y + h);
        if (a.x > p0.x + avail) break;
        const bool active = (i32)i == g_sessions.active;
        ImGui::PushID((int)i);
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        if (ImGui::InvisibleButton("##tab", ImVec2(b.x - a.x, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle)) {
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) close = (i32)i;
            else select = (i32)i;
        }
        const bool hov = ImGui::IsItemHovered();
        const bool tip = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip);
        // Material tabs: hovered ones light up, the selected one is marked by an accent bar on the header line.
        if (hov && !active) ui_hot_rect(dl, a, b);    // no hover box: the tab lights up
        if (active) {
            const f32 ih = px(cm.size * 0.2f);
            dl->AddRectFilled(ImVec2(a.x + px(cm.small * 0.5f), b.y - ih), ImVec2(b.x - px(cm.small * 0.5f), b.y), col32(g_pal.primary), ih, ImDrawFlags_RoundTop);
        }
        f32 x = a.x + px(cm.small * 0.7f);
        const f32 cy = a.y + h * 0.5f;
        sessui_draw_dot(dl, ImVec2(x + px(cm.small * 0.3f), cy), px(cm.small * 0.26f), info.badge);
        x += px(cm.small * 1.0f);
        const f32 close_w = px(cm.small * 1.4f);
        const bool show_close = active || hov;
        const f32 text_right = b.x - (show_close ? close_w + px(cm.small * 0.4f) : px(cm.small * 0.6f));
        const ImU32 tc = info.attention ? col32(g_pal.primary) : active ? col32(g_pal.on_surface) : col32(g_pal.on_surface_variant);
        const bool cut = text_ellipsis(dl, info.attention || active ? g_fonts.bold : g_fonts.regular, cm.size, ImVec2(x, a.y + px((h - cm.size) * 0.5f) - 1), tc,
                                       info.title, text_right - x);
        bool close_hov = false;
        if (show_close) {
            const ImVec2 cc(b.x - close_w * 0.5f - px(cm.small * 0.3f), cy);
            ImGui::SetCursorScreenPos(ImVec2(cc.x - close_w * 0.5f, cy - close_w * 0.5f));
            if (ImGui::InvisibleButton("##close", ImVec2(close_w, close_w))) close = (i32)i;
            close_hov = ImGui::IsItemHovered();
            if (close_hov) dl->AddRectFilled(ImVec2(cc.x - close_w * 0.5f, cy - close_w * 0.5f), ImVec2(cc.x + close_w * 0.5f, cy + close_w * 0.5f),
                                             col32(g_pal.on_surface, 0.1f), px(close_w * 0.3f));
            ui_icon(dl, cc, ICON_CLOSE, px(cm.small * 0.75f), col32(close_hov ? g_pal.on_surface : g_pal.on_surface_variant));
        }
        if (tip && !close_hov) {
            if (cut && info.badge != BADGE_NONE) ui_tooltip("%s \xE2\x80\x94 %s", info.title, sessui_badge_label(info.badge));
            else if (cut) ui_tooltip("%s", info.title);
            else if (info.badge != BADGE_NONE) ui_tooltip("%s", sessui_badge_label(info.badge));
        }
        ImGui::PopID();
    }
    dl->PopClipRect();
    // "+": new session in the active session's project.
    const f32 used = tab_w * (f32)tab_count;
    const ImVec2 pp(px(p0.x + (used < avail ? used : avail) + st.ItemSpacing.x * 0.5f), p0.y);
    ImGui::SetCursorScreenPos(ImVec2(pp.x, p0.y + px((h - ImGui::GetFrameHeight()) * 0.5f)));
    const bool in_chats = g_sessions.active >= 0 && chats_is(g_sessions.open[g_sessions.active].project);
    if (ui_icon_button("##new_tab", ICON_ADD, in_chats ? "New chat" : "New session in this project") && g_sessions.active >= 0 &&
        !state_new_session(g_sessions.open[g_sessions.active].project))
        sessui_flash("Couldn't create the session.", true);
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + st.ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
    if (close >= 0) state_close_tab(close);
    else if (select >= 0) {
        subview_close();
        g_sessions.active = select;
    }
}
