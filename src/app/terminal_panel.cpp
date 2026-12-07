// Terminal panel: sane-win-term's library (sane_term.h) drawn into the "Terminal" side-panel tab, set up with our
// window, fonts, look and settings folder. The message loop's part (key routing, input trust, frame calls) is in
// main_gui.cpp.
#include "app/terminal.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "project/paths.h"
#include "shell/launch.h"
#include "zc/str.h"
#include "imgui.h"
#include "sane_term.h"
#include <windows.h>

constexpr const char* PANEL_TITLE = "Terminal";

static bool s_ready;            // sane::init ran
static bool s_shown;            // the panel was drawn once (start-up tabs opened)

// Our own shortcuts win while the terminal has the keyboard: settings (Ctrl+,), show / hide the terminal (Ctrl+J,
// Ctrl+`), Search all chats (Ctrl+Shift+F), the Scratchpad (Ctrl+Shift+S) and the command palette (Ctrl+Shift+P).
// Everything else goes to the terminal's hotkeys and the shell.
static bool host_key(u32 vk, u32 mods) {
    if (mods == (sane::HOST_CTRL | sane::HOST_SHIFT) && (vk == 'F' || vk == 'S' || vk == 'P')) return true;
    return mods == sane::HOST_CTRL && (vk == VK_OEM_COMMA || vk == 'J' || vk == VK_OEM_3);
}

// New tabs start in the active session's root (the project's main folder, or a chat's scratch folder once it
// exists) unless the terminal's settings name a default directory.
static bool work_dir(char* out, u32 cap) {
    if (g_sessions.active < 0 || (u32)g_sessions.active >= g_sessions.count) return false;
    const OpenSession* o = &g_sessions.open[g_sessions.active];
    return state_session_root(o->project, o->id, false, out, cap);
}

static void set_look() { sane::set_look(theme_is_dark(), ImGui::GetStyle().FontScaleDpi); }

// sane-term-broker.exe next to Overseer.dll: the elevated helper of admin tabs (no code of ours runs elevated).
static void set_broker() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW((HMODULE)app_module(), path, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash || wcscpy_s(slash + 1, MAX_PATH - (size_t)(slash + 1 - path), L"sane-term-broker.exe")) return;
    sane::set_broker_exe(path);
}

APP_HOOK(terminal_init, HOOK_INIT) {
    sane::Host h = {};
    h.hwnd = app_hwnd();
    h.wake = app_wake;
    h.wake_in = app_wake_in;
    h.dpi_scale = app_dpi_scale;
    h.window_active = app_window_active;
    h.host_key = host_key;
    h.work_dir = work_dir;
    // Its own settings file in our config folder; none with --ini none.
    char ini8[MAX_PATH * 3];
    wchar_t ini[MAX_PATH];
    h.ini_none = paths_ini_none() || !paths_config_file("sane-term.ini", ini8, sizeof(ini8)) ||
                 !wide_from_utf8(ini, MAX_PATH, ini8);
    if (!h.ini_none) h.ini_path = ini;
    s_ready = sane::init(&h);
    if (!s_ready) return;
    const sane::Fonts fonts = { g_fonts.regular, g_fonts.bold, g_fonts.mono, nullptr };
    sane::set_fonts(&fonts);
    set_broker();
}

// ---- public API ------------------------------------------------------------------------------------------

static bool show(u32 tab) {
    if (!tab) return false;
    s_shown = true;             // opened on purpose: no start-up tabs on top of it
    panel_focus(PANEL_TITLE);
    return true;
}

bool terminal_open(const TermOpen* o) {
    if (!o || !s_ready) return false;
    if (!o->cmdline || !o->cmdline[0]) return show(sane::open_profile(nullptr, false, o->cwd));
    static char env[4096];
    if (!shell_env_merge(nullptr, o->env, o->env_count, env, sizeof(env))) return false;
    sane::Command c = {};
    c.title = o->title;
    c.cmdline = o->cmdline;
    c.env = env;
    c.dir = o->cwd;
    c.close_on_exit = o->close_on_exit;
    return show(sane::open_command(&c));
}

bool terminal_open_shell(const char* dir) { return s_ready && show(sane::open_profile(nullptr, false, dir)); }

u32 terminal_open_profile(const char* profile, const char* dir) {
    if (!s_ready) return 0;
    const u32 tab = sane::open_profile(profile, false, dir);
    show(tab);
    return tab;
}

// ---- panel -----------------------------------------------------------------------------------------------

PANEL(draw_terminal_panel, "Terminal", DOCK_RIGHT) {      // a tab of the side panel (app/shell.h)
    if (!s_ready) {
        ImGui::TextDisabled("Terminal unavailable.");
        return;
    }
    terminal_dev_panel();
    if (!s_shown) {             // first shown: the terminal's start-up tabs (default: the default shell)
        s_shown = true;
        if (!sane::tab_count()) sane::open_start_tabs(nullptr);
    }
    set_look();
    sane::draw();
}

APP_HOOK(terminal_frame, HOOK_FRAME) {
    if (!s_ready) return;
    terminal_dev_frame();
    set_look();
    sane::draw_windows();       // its settings window and New tab dialog
}

APP_HOOK(terminal_shutdown, HOOK_SHUTDOWN) {
    if (s_ready) sane::shutdown();
    s_ready = false;
}
