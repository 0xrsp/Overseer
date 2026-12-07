// Browser panel: tab strip, navigation toolbar, address bar and the off-screen rendered page (DESIGN.md §8).
#include "app/browser_panel.h"
#include "app/app.h"
#include "app/cef_internal.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <stdio.h>

static char s_addr[2048];
static u32 s_addr_tab;
static bool s_addr_editing, s_focus_addr;
static bool s_view_focused;
static u32 s_focus_tab;
static u32 s_ui_selected;       // tab ImGui showed last frame

bool browser_has_keyboard() { return s_view_focused; }

static const char* active_project() {
    const i32 a = g_sessions.active;
    return a >= 0 && (u32)a < g_sessions.count ? g_sessions.open[a].project : "";
}

static void set_view_focus(CefTab* t, bool focused) {
    if (s_view_focused && s_focus_tab && s_focus_tab != (t ? t->id : 0)) cef_input_focus(cef_tab_by_id(s_focus_tab), false);
    if (focused != s_view_focused || (t && t->id != s_focus_tab)) cef_input_focus(t, focused);
    s_view_focused = focused;
    s_focus_tab = focused && t ? t->id : 0;
}

static void new_tab() {
    if (browser_tab_create("about:blank", active_project(), false)) s_focus_addr = true;
}

static void draw_unavailable() {
    ImGui::Spacing();
    ImGui::TextColored(g_pal.warn, ICON_WARNING "  Browser unavailable");
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", browser_unavailable_reason());
    ImGui::TextDisabled("The CEF runtime is copied next to Overseer.exe by the build (target cef_runtime).");
    ImGui::PopTextWrapPos();
}

static void tab_label(const BrowserTabInfo& i, char* out, u32 cap) {
    const char* t = *i.title ? i.title : *i.url && strcmp(i.url, "about:blank") ? i.url : "New tab";
    char shortened[96];
    str_copy(shortened, 28, t);
    if (strlen(t) > 27) str_append(shortened, sizeof(shortened), "\xE2\x80\xA6");
    snprintf(out, cap, "%s%s###btab%u", i.agent_owned ? "agent \xC2\xB7 " : "", shortened, i.id);
}

static void draw_tab_strip(const BrowserTabInfo* tabs, u32 n) {
    const u32 want = browser_tab_selected();
    // Mixed, not Scroll: ImGui can't scroll past the left edge of a tab wider than the strip, which hid its close button.
    if (!ImGui::BeginTabBar("##browser-tabs", ImGuiTabBarFlags_FittingPolicyMixed | ImGuiTabBarFlags_NoTooltip)) return;
    u32 shown = 0;
    for (u32 k = 0; k < n; ++k) {
        const BrowserTabInfo& i = tabs[k];
        char label[160];
        tab_label(i, label, sizeof(label));
        bool open = true;
        const ImGuiTabItemFlags f = (i.id == want && want != s_ui_selected) ? ImGuiTabItemFlags_SetSelected : 0;
        if (i.agent_owned) {
            ImGui::PushStyleColor(ImGuiCol_Tab, theme_mix(ImGui::GetStyleColorVec4(ImGuiCol_Tab), g_pal.primary, 0.18f));
            ImGui::PushStyleColor(ImGuiCol_TabSelected, theme_mix(ImGui::GetStyleColorVec4(ImGuiCol_TabSelected), g_pal.primary, 0.25f));
        }
        const bool sel = ImGui::BeginTabItem(label, &open, f);
        if (i.agent_owned) ImGui::PopStyleColor(2);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ui_tooltip("%s%s\n%s", i.agent_owned ? "[agent] " : "", i.title, i.url);
        if (sel) {
            shown = i.id;
            ImGui::EndTabItem();
        }
        if (!open) browser_tab_close(i.id);
    }
    if (ImGui::TabItemButton(ICON_ADD, ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) new_tab();
    ImGui::EndTabBar();
    if (shown && shown != want && want == s_ui_selected) browser_tab_select(shown);   // user clicked a tab
    s_ui_selected = shown ? shown : want;
}

static void draw_toolbar(CefTab* t) {
    const BrowserTabInfo& i = t->info;
    if (browser_icon_button("##back", BICON_BACK, i.can_back, "Back")) { cef_tab_mark_user_nav(t); browser_back(i.id); }
    ImGui::SameLine(0, 2);
    if (browser_icon_button("##fwd", BICON_FORWARD, i.can_forward, "Forward")) { cef_tab_mark_user_nav(t); browser_forward(i.id); }
    ImGui::SameLine(0, 2);
    if (i.loading) {
        if (browser_icon_button("##stop", BICON_STOP, true, "Stop")) browser_stop(i.id);
    } else if (browser_icon_button("##reload", BICON_RELOAD, true, "Reload")) {
        cef_tab_mark_user_nav(t);
        browser_reload(i.id);
    }
    ImGui::SameLine();
    const f32 menu_w = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - menu_w - ImGui::GetStyle().ItemSpacing.x);
    if (s_addr_tab != i.id || !s_addr_editing) {
        str_copy(s_addr, sizeof(s_addr), strcmp(i.url, "about:blank") ? i.url : "");
        s_addr_tab = i.id;
    }
    if (s_focus_addr) {
        ImGui::SetKeyboardFocusHere();
        s_focus_addr = false;
        set_view_focus(t, false);
    }
    const bool enter = ImGui::InputTextWithHint("##address", "Search or type a URL", s_addr, sizeof(s_addr),
                                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    s_addr_editing = ImGui::IsItemActive();
    if (enter) {
        cef_tab_mark_user_nav(t);
        browser_navigate(i.id, s_addr);
        s_addr_editing = false;
        set_view_focus(t, true);
    }
    ImGui::SameLine();
    if (browser_icon_button("##menu", BICON_MENU, true, "More")) ImGui::OpenPopup("##browser-menu");
    if (ImGui::BeginPopup("##browser-menu")) {
        if (ImGui::MenuItem("New tab")) new_tab();
        if (ImGui::MenuItem("Reload, ignoring the cache", nullptr, false, t->browser != nullptr)) t->browser->reload_ignore_cache(t->browser);
        if (ImGui::MenuItem("Developer tools", nullptr, false, t->host != nullptr)) {
            cef_window_info_t wi = {};
            wi.size = sizeof(wi);
            wi.style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_VISIBLE;
            wi.bounds = { (int)CW_USEDEFAULT, (int)CW_USEDEFAULT, (int)CW_USEDEFAULT, (int)CW_USEDEFAULT };
            wi.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
            cef_browser_settings_t bs = {};
            bs.size = sizeof(bs);
            t->host->show_dev_tools(t->host, &wi, nullptr, &bs, nullptr);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Clear cookies and site data", nullptr, false, true)) browser_clear_profile(i.project_id);
        if (*i.project_id) ImGui::TextDisabled("Profile: project %s", i.project_id);
        else ImGui::TextDisabled("Profile: default");
        ImGui::TextDisabled("Rendering: %s", t->accelerated ? "GPU (shared texture)" : "software");
        ImGui::EndPopup();
    }
}

static void draw_progress(const CefTab* t) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, h = 2.0f * theme_scale();
    if (t->info.loading) {
        const f32 f = t->info.progress > 0.05f ? t->info.progress : 0.05f;
        ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + w * f, p.y + h), ImGui::GetColorU32(g_pal.primary));
    }
    ImGui::Dummy(ImVec2(w, h));
}

static void draw_view(CefTab* t) {
    if (t->crashed) {
        ImGui::Spacing();
        ImGui::TextColored(g_pal.error, "The page crashed.");
        if (ImGui::Button("Reload")) browser_reload(t->info.id);
        return;
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 size = ImGui::GetContentRegionAvail();
    if (size.x < 16) size.x = 16;
    if (size.y < 16) size.y = 16;
    cef_view_set(pos.x, pos.y, (u32)size.x, (u32)size.y);
    ImGui::InvisibleButton("##view", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);
    }
    if (ImGui::IsItemActivated()) set_view_focus(t, true);
    const bool clicked_elsewhere = !hovered && (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1));
    const bool active = app_window_active() || g_cef_dev_input;
    if (s_view_focused && (clicked_elsewhere || !active || s_addr_editing)) set_view_focus(t, false);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 end(pos.x + size.x, pos.y + size.y);
    dl->PushClipRect(pos, end, true);
    if (t->view.srv) {
        dl->AddRectFilled(pos, end, IM_COL32(255, 255, 255, 255));
        dl->AddImage((ImTextureID)(intptr_t)t->view.srv, pos, ImVec2(pos.x + t->view.w, pos.y + t->view.h));
    } else {
        dl->AddText(ImVec2(pos.x + 12, pos.y + 12), ImGui::GetColorU32(ImGuiCol_TextDisabled), "Loading\xE2\x80\xA6");
    }
    if (t->popup_shown && t->popup.srv) {
        const f32 s = cef_view_scale();
        const ImVec2 a(pos.x + t->popup_rect.x * s, pos.y + t->popup_rect.y * s);
        dl->AddImage((ImTextureID)(intptr_t)t->popup.srv, a, ImVec2(a.x + t->popup.w, a.y + t->popup.h));
    }
    dl->PopClipRect();
    if (s_view_focused) {
        ImVec4 c = g_pal.primary;
        c.w *= 0.35f;
        dl->AddRect(pos, end, ImGui::GetColorU32(c));
    }

    if (hovered) {
        ImGui::SetMouseCursor(cef_input_imgui_cursor(t->cursor));
        if (*t->tooltip) ui_tooltip("%s", t->tooltip);
    }
    CefViewInput in = { pos.x, pos.y, size.x, size.y, hovered, s_view_focused && s_focus_tab == t->id };
    cef_input_frame(t, &in);
    if (in.focused) ImGui::SetNextFrameWantCaptureKeyboard(true);
}

PANEL(draw_browser_panel, "Browser", DOCK_RIGHT) {
    const u8 st = browser_state();
    if (st == BROWSER_UNAVAILABLE) { draw_unavailable(); return; }
    if (st != BROWSER_READY) { ImGui::TextDisabled("Starting the browser\xE2\x80\xA6"); return; }
    BrowserTabInfo tabs[BROWSER_MAX_TABS];
    const u32 n = browser_tab_list(tabs, BROWSER_MAX_TABS);
    if (!n) {
        ImGui::Spacing();
        ImGui::TextDisabled("No tabs open.");
        if (ui_button(ICON_ADD "  New tab")) new_tab();
        return;
    }
    draw_tab_strip(tabs, n);
    CefTab* t = cef_tab_by_id(browser_tab_selected());
    if (!t) return;
    draw_toolbar(t);
    draw_progress(t);
    draw_view(t);
}
