// Settings window (File > Settings…, Ctrl+,): General, Models, Instructions, Permissions, MCP servers, About. Pages edit
// g_config live; state_config_changed() debounces the save. Also applies the saved theme / font size at start.
#include "app/settings_ui.h"
#include "app/app.h"
#include "app/icons.h"
#include "app/palette.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "zc/str.h"
#include "imgui.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>

static bool s_open, s_focus_next, s_popup_was_open;
static u8 s_page;
static const char* const PAGE_NAMES[SET_PAGE_COUNT] = { "General", "Models", "Instructions", "Permissions", "MCP servers", "About" };
static const char* const PAGE_ICONS[SET_PAGE_COUNT] = { ICON_SETTINGS, ICON_BOLT, ICON_DOCUMENT, ICON_SHIELD, ICON_PUZZLE, ICON_INFO };

f32 settings_label_w() { return floorf(ImGui::GetFontSize() * 9.5f); }

void settings_ui_open_page(u8 page) {
    if (page < SET_PAGE_COUNT) s_page = page;
    if (!s_open) settings_pages_reset();
    s_open = true;
    s_focus_next = true;
}

void settings_ui_open() { settings_ui_open_page(s_page); }

void settings_ui_jump(u8 page, const char* row) {
    settings_ui_open_page(page);
    ui_jump_arm(row);
}

const char* settings_page_name(u8 page) { return page < SET_PAGE_COUNT ? PAGE_NAMES[page] : ""; }

bool settings_ui_is_open() { return s_open; }

void settings_pages_reset() {
    settings_reset_general();
    settings_reset_instructions();
}

static void draw_page() {
    switch (s_page) {
        case SET_GENERAL: settings_draw_general(); break;
        case SET_MODELS: settings_draw_models(); break;
        case SET_INSTRUCTIONS: settings_draw_instructions(); break;
        case SET_PERMISSIONS: settings_draw_permissions(); break;
        case SET_MCP: settings_draw_mcp(); break;
        case SET_ABOUT: settings_draw_about(); break;
        default: break;
    }
}

APP_HOOK(settings_ui_frame, HOOK_FRAME) {
    if (!s_open) return;
    ui_next_window_size(60.0f, 42.0f);
    if (s_focus_next) {
        ImGui::SetNextWindowFocus();
        s_focus_next = false;
    }
    if (ui_begin_dialog("Settings###settings_ui", &s_open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (focused && !ImGui::GetIO().WantTextInput && !s_popup_was_open && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) s_open = false;
        const f32 fs = ImGui::GetFontSize();
        if (ui_begin_pane("##settings_nav", ImVec2(floorf(fs * 10.0f), 0.0f))) {
            for (u8 i = 0; i < SET_PAGE_COUNT; ++i) {
                char label[64];
                const bool dirty = i == SET_INSTRUCTIONS && settings_instructions_dirty();
                snprintf(label, sizeof(label), "%s   %s%s###page%u", PAGE_ICONS[i], PAGE_NAMES[i], dirty ? " \xE2\x80\xA2" : "", i);
                if (ui_selectable(label, s_page == i, 0, ImVec2(0.0f, ImGui::GetFrameHeight()))) s_page = i;
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("##settings_page", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding)) {
            ui_jump_scope(true);
            draw_page();
            ui_jump_scope(false);
        }
        ImGui::EndChild();
        s_popup_was_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    } else {
        s_popup_was_open = false;
    }
    ImGui::End();
}

// Saved theme / font size / interface zoom: applied on the first frame (the config is loaded by then), and the font
// size / zoom whenever they change. ADE_THEME (dev) wins over the saved theme.
APP_HOOK(settings_apply_frame, HOOK_FRAME) {
    static bool s_started;
    static f32 s_font_applied;
    if (!s_started) {
        s_started = true;
        if (!GetEnvironmentVariableA("ADE_THEME", nullptr, 0)) theme_set(g_config.theme);
        app_wake();
    }
    theme_set_zoom(g_config.ui_zoom);       // no-op unless it changed
    f32 size = g_config.font_size;
    if (!(size >= 8.0f && size <= 32.0f)) size = CONFIG_FONT_SIZE_DEFAULT;
    if (size != s_font_applied) {
        s_font_applied = size;
        ImGui::GetStyle().FontScaleMain = size / 15.0f;
        app_wake();
    }
}

// ---- command palette: the pages, and the rows each page lists (settings_ui_<page>.cpp) ---------------------------

static void run_setting(const PaletteItem* it) { settings_ui_jump((u8)it->n, it->b); }

void palette_add_settings(PaletteSink* out, u8 page, const PaletteSetting* rows, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        PaletteItem* it = palette_add(out, PAL_SETTING, rows[i].label, run_setting);
        if (!it) return;
        snprintf(it->detail, sizeof(it->detail), rows[i].section ? "Settings \xE2\x80\xBA %s \xE2\x80\xBA %s" : "Settings \xE2\x80\xBA %s",
                 settings_page_name(page), rows[i].section);
        str_copy(it->b, sizeof(it->b), rows[i].row ? rows[i].row : rows[i].label);
        it->keywords = rows[i].keywords;
        it->n = page;
    }
}

static void run_page(const PaletteItem* it) { settings_ui_open_page((u8)it->n); }

PALETTE_SOURCE(settings_pages_palette) {
    static const char* const KEYWORDS[SET_PAGE_COUNT] = {
        "appearance theme font window editor shell", "default model effort provider", "prompt agents.md claude.md preamble",
        "rules allow deny mode", "mcp tools servers", "version update storage folders"
    };
    for (u8 i = 0; i < SET_PAGE_COUNT; ++i) {
        char label[64];
        snprintf(label, sizeof(label), "Settings: %s", PAGE_NAMES[i]);
        PaletteItem* it = palette_add(out, PAL_SETTING, label, run_page);
        if (!it) return;
        str_copy(it->detail, sizeof(it->detail), "Settings page");
        it->icon = PAGE_ICONS[i];
        it->keywords = KEYWORDS[i];
        it->n = i;
    }
}
