// Tab strip of the open sessions at the top of the Chat panel (app/chat_internal.h): state dot, title, close
// button; click selects, middle click closes, "+" starts a session in the active session's project (a chat when the
// active session is one).
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/notify.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "core/str.h"
#include "imgui_internal.h"
#include <string.h>

namespace {
struct TabInfo {
    char title[128];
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

// Draws text cut with an ellipsis to fit max_w.
static void text_ellipsis(ImDrawList* dl, ImFont* font, f32 size, ImVec2 at, ImU32 col, const char* s, f32 max_w) {
    const char* end = s + strlen(s);
    if (text_width(font, size, s, end) <= max_w) {
        dl->AddText(font, size, at, col, s, end);
        return;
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
}

void chat_tabs_draw() {
    if (!g_sessions.count) return;
    const ChatMetrics cm = chat_metrics();
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 h = px(ImGui::GetFrameHeight() + 2);
    const f32 plus_w = h;
    const f32 avail = ImGui::GetContentRegionAvail().x - plus_w - st.ItemSpacing.x;
    const f32 max_w = px(cm.size * 15.0f), min_w = px(cm.size * 5.0f);
    f32 tab_w = avail / (f32)g_sessions.count;
    tab_w = tab_w > max_w ? max_w : tab_w < min_w ? min_w : tab_w;
    i32 close = -1, select = -1;
    dl->AddLine(ImVec2(p0.x, p0.y + h), ImVec2(p0.x + ImGui::GetContentRegionAvail().x, p0.y + h), col32(g_pal.outline_variant));
    dl->PushClipRect(p0, ImVec2(p0.x + avail, p0.y + h + 1), true);
    for (u32 i = 0; i < g_sessions.count; ++i) {
        TabInfo info;
        read_tab(i, &info);
        const ImVec2 a(px(p0.x + tab_w * (f32)i), p0.y), b(px(p0.x + tab_w * (f32)(i + 1)) - 1, p0.y + h);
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
        if (hov) ImGui::SetItemTooltip("%s%s%s", info.title, info.badge ? " \xE2\x80\x94 " : "", sessui_badge_label(info.badge));
        const f32 round = px(cm.size * 0.4f);
        if (active) {
            dl->AddRectFilled(a, b, col32(g_pal.surface), round, ImDrawFlags_RoundTop);
            dl->AddRect(a, ImVec2(b.x, b.y + 1), col32(g_pal.outline_variant), round, 1.0f, ImDrawFlags_RoundTop);
            dl->AddRectFilled(ImVec2(a.x + 1, b.y - 1), ImVec2(b.x - 1, b.y + 1), col32(g_pal.surface));
            dl->AddRectFilled(ImVec2(a.x + round, a.y), ImVec2(b.x - round, a.y + 2), col32(g_pal.primary));
        } else if (hov) {
            dl->AddRectFilled(a, b, col32(g_pal.on_surface, 0.05f), round, ImDrawFlags_RoundTop);
        }
        f32 x = a.x + px(cm.small * 0.7f);
        const f32 cy = a.y + h * 0.5f;
        sessui_draw_dot(dl, ImVec2(x + px(cm.small * 0.3f), cy), px(cm.small * 0.26f), info.badge);
        x += px(cm.small * 1.0f);
        const f32 close_w = px(cm.small * 1.4f);
        const bool show_close = active || hov;
        const f32 text_right = b.x - (show_close ? close_w + px(cm.small * 0.4f) : px(cm.small * 0.6f));
        const ImU32 tc = info.attention ? col32(g_pal.primary) : active ? col32(g_pal.on_surface) : col32(g_pal.on_surface_variant);
        text_ellipsis(dl, info.attention ? g_fonts.bold : g_fonts.regular, cm.small, ImVec2(x, a.y + px((h - cm.small) * 0.5f)), tc, info.title,
                      text_right - x);
        if (show_close) {
            const ImVec2 cc(b.x - close_w * 0.5f - px(cm.small * 0.3f), cy);
            ImGui::SetCursorScreenPos(ImVec2(cc.x - close_w * 0.5f, cy - close_w * 0.5f));
            if (ImGui::InvisibleButton("##close", ImVec2(close_w, close_w))) close = (i32)i;
            const bool ch = ImGui::IsItemHovered();
            if (ch) dl->AddCircleFilled(cc, close_w * 0.5f, col32(g_pal.on_surface, 0.1f), 16);
            const f32 k = px(cm.small * 0.22f);
            const ImU32 xc = col32(ch ? g_pal.on_surface : g_pal.on_surface_variant);
            dl->AddLine(ImVec2(cc.x - k, cc.y - k), ImVec2(cc.x + k, cc.y + k), xc, 1.3f);
            dl->AddLine(ImVec2(cc.x - k, cc.y + k), ImVec2(cc.x + k, cc.y - k), xc, 1.3f);
        }
        ImGui::PopID();
    }
    dl->PopClipRect();
    // "+": new session in the active session's project.
    const f32 used = tab_w * (f32)g_sessions.count;
    const ImVec2 pp(px(p0.x + (used < avail ? used : avail) + st.ItemSpacing.x * 0.5f), p0.y);
    ImGui::SetCursorScreenPos(pp);
    if (ImGui::InvisibleButton("##new_tab", ImVec2(plus_w, h)) && g_sessions.active >= 0 &&
        !state_new_session(g_sessions.open[g_sessions.active].project))
        sessui_flash("Couldn't create the session.", true);
    const bool ph = ImGui::IsItemHovered();
    const bool in_chats = g_sessions.active >= 0 && chats_is(g_sessions.open[g_sessions.active].project);
    ImGui::SetItemTooltip(in_chats ? "New chat" : "New session in this project");
    const ImVec2 pc(pp.x + plus_w * 0.5f, pp.y + h * 0.5f);
    if (ph) dl->AddCircleFilled(pc, plus_w * 0.36f, col32(g_pal.on_surface, 0.08f), 16);
    const f32 k = px(cm.small * 0.36f);
    const ImU32 pcol = col32(ph ? g_pal.on_surface : g_pal.on_surface_variant);
    dl->AddLine(ImVec2(pc.x - k, pc.y), ImVec2(pc.x + k, pc.y), pcol, 1.4f);
    dl->AddLine(ImVec2(pc.x, pc.y - k), ImVec2(pc.x, pc.y + k), pcol, 1.4f);
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + st.ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
    if (close >= 0) state_close_session(close);
    else if (select >= 0) g_sessions.active = select;
}
