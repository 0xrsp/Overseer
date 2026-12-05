// Close to tray and the "agents still running" question before quitting (app/quit.h).
#include "app/quit.h"
#include "app/app.h"
#include "app/editor_window.h"
#include "app/panel.h"
#include "app/single_instance.h"
#include "app/state.h"
#include "app/ui_widgets.h"
#include "app/update.h"
#include "project/paths.h"
#include "imgui.h"
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <stdio.h>

constexpr UINT WM_APP_TRAY = WM_APP + 2;
constexpr UINT TRAY_ID = 1;
enum : UINT { CMD_OPEN = 1, CMD_QUIT };
static const char* const ASK_TITLE = "Quit Overseer?";

static bool s_in_tray;              // the window is hidden behind the tray icon
static bool s_ask;                  // open the question on the next frame
static UINT s_taskbar_created;      // Explorer (re)started: icons must be added again

static u32 running_agents() {
    u32 n = 0;
    for (u32 i = 0; i < g_sessions.count; ++i) n += sess_busy(g_sessions.open[i].s);
    return n;
}

static bool tray_icon(DWORD op) {
    HWND hwnd = (HWND)app_hwnd();
    NOTIFYICONDATAW nid = { sizeof(nid) };
    nid.hWnd = hwnd;
    nid.uID = TRAY_ID;
    if (op == NIM_DELETE) return Shell_NotifyIconW(NIM_DELETE, &nid) != 0;
    const UINT dpi = GetDpiForWindow(hwnd);
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, dpi ? dpi : 96);
    static HICON s_icon;
    if (!s_icon) s_icon = (HICON)LoadImageW((HMODULE)app_module(), L"ADE_ICON", IMAGE_ICON, size, size, LR_DEFAULTCOLOR);
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = s_icon;
    wcscpy_s(nid.szTip, paths_dev_build() ? L"Overseer (dev)" : L"Overseer");
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) return false;
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    return true;
}

static void to_tray() {
    HWND hwnd = (HWND)app_hwnd();
    if (s_in_tray) return;
    if (!tray_icon(NIM_ADD)) {          // no notification area (Explorer not running): don't lose the window
        ShowWindow(hwnd, SW_MINIMIZE);
        return;
    }
    s_in_tray = true;
    ShowWindow(hwnd, SW_HIDE);
}

static void show_window() {
    HWND hwnd = (HWND)app_hwnd();
    if (s_in_tray) {
        s_in_tray = false;
        tray_icon(NIM_DELETE);
        ShowWindow(hwnd, SW_SHOW);
    }
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    app_wake();
}

void quit_request() {
    if (!running_agents() && !editor_has_unsaved()) {
        app_quit();
        return;
    }
    show_window();
    s_ask = true;
}

void quit_close_window() {
    if (g_config.close_to_tray && !g_args.scripted) to_tray();
    else quit_request();
}

static void tray_menu(HWND hwnd, int x, int y) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, CMD_OPEN, L"Open Overseer");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_QUIT, L"Quit");
    SetMenuDefaultItem(menu, CMD_OPEN, FALSE);
    SetForegroundWindow(hwnd);          // else the menu doesn't close when clicking elsewhere
    const UINT cmd = (UINT)TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, x, y, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (cmd == CMD_OPEN) show_window();
    else if (cmd == CMD_QUIT) quit_request();
}

bool quit_wnd_msg(void* hwnd, u32 msg, u64 wp, i64 lp) {
    if (!s_taskbar_created) s_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    if (msg == WM_APP_TRAY) {
        switch (LOWORD(lp)) {
            case NIN_SELECT:
            case NIN_KEYSELECT:
            case WM_LBUTTONDBLCLK: show_window(); break;
            case WM_CONTEXTMENU: tray_menu((HWND)hwnd, GET_X_LPARAM(wp), GET_Y_LPARAM(wp)); break;
        }
        return true;
    }
    if (msg == instance_show_message()) {
        show_window();
        return true;
    }
    if (msg == s_taskbar_created && s_in_tray) {
        if (!tray_icon(NIM_ADD)) show_window();
        return true;
    }
    return false;
}

APP_HOOK(quit_frame, HOOK_FRAME) {
    if (s_ask) {
        s_ask = false;
        ImGui::OpenPopup(ASK_TITLE);
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 24.0f, 0.0f));
    if (!ImGui::BeginPopupModal(ASK_TITLE, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize)) return;
    const u32 n = running_agents();
    const bool unsaved = editor_has_unsaved();
    char msg[160];
    if (n && unsaved)
        snprintf(msg, sizeof(msg), n == 1 ? "1 agent is still running, and the editor has unsaved changes."
                                          : "%u agents are still running, and the editor has unsaved changes.", n);
    else if (n)
        snprintf(msg, sizeof(msg), n == 1 ? "1 agent is still running." : "%u agents are still running.", n);
    else if (unsaved)
        snprintf(msg, sizeof(msg), "The editor has unsaved changes.");
    else
        snprintf(msg, sizeof(msg), "All agents have finished and all files are saved.");
    ImGui::TextWrapped("%s", msg);
    if (n && unsaved) ui_hint("Quitting stops running agents (queued messages are dropped) and discards unsaved edits in the editor.");
    else if (n) ui_hint("Quitting stops them: each turn ends where it is (what it wrote so far is kept) and queued messages are dropped.");
    else if (unsaved) ui_hint("Quitting discards unsaved edits in the pop-out editor.");
    ImGui::Spacing();
    const bool relaunch = update_relaunch_pending();
    if (ui_button(relaunch ? "Restart" : "Quit", (n || unsaved) ? UI_BTN_DANGER : UI_BTN_FILLED)) {
        ImGui::CloseCurrentPopup();
        app_quit();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ImGui::CloseCurrentPopup();
        update_cancel_relaunch();
    }
    ImGui::EndPopup();
    if (n || unsaved) app_wake_in(0.5);            // the count follows agents finishing / files being saved
}

APP_HOOK(quit_shutdown, HOOK_SHUTDOWN) {
    if (s_in_tray) tray_icon(NIM_DELETE);
    s_in_tray = false;
}
