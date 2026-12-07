// File > Accounts… / Settings…, Ctrl+, , opening the accounts manager on the first run, and the dev variable
// ADE_OPEN that opens a window for scripted screenshots:
//   ADE_OPEN=accounts | accounts:<id> | accounts:add[<choice>] | settings | settings:<general|instructions|permissions|mcp|about>
//            | project (the first project) | project:<id>
#include "app/accounts_ui.h"
#include "app/app.h"
#include "app/palette.h"
#include "app/panel.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/windows.h"
#include "imgui.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

COMMAND(cmd_accounts, "File", "Accounts\xE2\x80\xA6", nullptr, "api keys login sign in providers") { accounts_ui_open(); }
COMMAND(cmd_settings, "File", "Settings\xE2\x80\xA6", "Ctrl+,", "preferences options configuration") { settings_ui_open(); }

APP_HOOK(menu_main_file, HOOK_MENU) {
    // Appends to main_gui's File menu (same label = same menu).
    if (!ImGui::BeginMenu("File")) return;
    ImGui::Separator();
    MENU_COMMAND(cmd_accounts);
    MENU_COMMAND(cmd_settings);
    ImGui::EndMenu();
}

static void open_from_env() {
    char v[96];
    const DWORD n = GetEnvironmentVariableA("ADE_OPEN", v, sizeof(v));
    if (!n || n >= sizeof(v)) return;
    char* arg = strchr(v, ':');
    if (arg) *arg++ = 0;
    if (!strcmp(v, "accounts")) {
        if (!arg) accounts_ui_open();
        else if (!strncmp(arg, "add", 3)) accounts_ui_open_add((u8)strtoul(arg + 3, nullptr, 10));
        else accounts_ui_open_at((u32)strtoul(arg, nullptr, 10));
    } else if (!strcmp(v, "settings")) {
        static const char* const PAGES[SET_PAGE_COUNT] = { "general", "models", "instructions", "permissions", "mcp", "about" };
        u8 page = SET_GENERAL;
        for (u8 i = 0; arg && i < SET_PAGE_COUNT; ++i)
            if (!strcmp(arg, PAGES[i])) page = i;
        settings_ui_open_page(page);
    } else if (!strcmp(v, "project")) {
        if (arg) project_settings_open(arg);
        else if (g_projects.rows.count) project_settings_open(g_projects.rows.data[0].id);
    }
}

APP_HOOK(menu_main_frame, HOOK_FRAME) {
    static bool s_started;
    if (!s_started) {           // first frame: the state is loaded by now
        s_started = true;
        if (!g_args.scripted && !g_accounts.rows.count) accounts_ui_open();
        open_from_env();
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) settings_ui_open();
}
