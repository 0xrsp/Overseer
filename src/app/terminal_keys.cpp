// Keyboard routing for the terminal (from sane-win-term's main_gui): while the terminal view has focus, key
// messages go to the active tab before TranslateMessage / ImGui. Left to ImGui on purpose (app hotkeys): modifier
// keys, Ctrl+Shift+<letter> (Ctrl+Shift+C / V = copy / paste, handled by the panel), Ctrl+, (settings), Ctrl+Tab,
// Alt+F4 / Alt+Space. Text keys are translated here, so ImGui never sees keys meant for the shell.
#include "app/app.h"
#include "app/panel.h"
#include "app/terminal_internal.h"
#include "term/input.h"
#include <windows.h>

static wchar_t s_high_surrogate;
static bool s_pass_chars;       // the last key went to ImGui: its WM_CHAR (e.g. 0x03 of Ctrl+Shift+C) goes there too

static bool is_modifier_vk(u32 vk) {
    switch (vk) {
        case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL: case VK_RCONTROL:
        case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_CAPITAL: case VK_NUMLOCK: case VK_SCROLL:
            return true;
    }
    return false;
}

// Shift / Ctrl / Alt at the time of the message being processed. AltGr arrives as LeftCtrl + RightAlt: it types
// text, so it is neither Ctrl nor Alt (a plain Right Alt on layouts without AltGr stays Alt).
static u8 key_mods() {
    u8 m = 0;
    if (GetKeyState(VK_SHIFT) < 0) m |= KMOD_SHIFT;
    if (GetKeyState(VK_CONTROL) < 0) m |= KMOD_CTRL;
    if (GetKeyState(VK_MENU) < 0) m |= KMOD_ALT;
    if (GetKeyState(VK_RMENU) < 0 && GetKeyState(VK_LCONTROL) < 0) m &= (u8)~(KMOD_CTRL | KMOD_ALT);
    return m;
}

static bool is_app_hotkey(u32 vk, u8 mods) {
    if (mods == KMOD_ALT && (vk == VK_F4 || vk == VK_SPACE)) return true;              // close / window menu
    if ((mods & KMOD_CTRL) && !(mods & KMOD_ALT) && vk == VK_TAB) return true;        // Ctrl+Tab, Ctrl+Shift+Tab
    if (mods == KMOD_CTRL && vk == VK_OEM_COMMA) return true;                          // settings
    if (mods == (KMOD_CTRL | KMOD_SHIFT) && vk >= 'A' && vk <= 'Z') return true;      // copy / paste / app commands
    return false;
}

static bool on_key(const MSG* msg) {
    const u32 vk = (u32)msg->wParam;
    if (is_modifier_vk(vk)) return false;       // ImGui tracks modifiers (Shift+click, Ctrl+wheel)
    const u8 mods = key_mods();
    s_pass_chars = false;
    if (is_app_hotkey(vk, mods)) {
        s_pass_chars = true;
        return false;
    }
    TermTab* t = term_tabs_active();
    const u32 st = t->state.load();
    if (st == TTS_EXITED || st == TTS_FAILED) {
        if (mods == 0 && vk == VK_RETURN) term_tabs_restart(t);
        else if (mods == 0 && vk == VK_ESCAPE) term_tabs_close(t);
        return true;
    }
    if (!term_tab_is_live(t)) return true;
    if (vk == VK_INSERT && mods == KMOD_SHIFT) {
        term_view_paste(t);
        return true;
    }
    if (vk == VK_INSERT && mods == KMOD_CTRL && term_view_has_selection(t)) {
        term_view_copy(t);
        return true;
    }
    if (vk == 'C' && mods == KMOD_CTRL && term_view_has_selection(t)) {
        term_view_copy(t);      // Ctrl+C copies a selection; without one it is ^C
        return true;
    }
    if (term_view_key(t, vk, mods)) return true;
    TranslateMessage(msg);      // text: WM_CHAR / WM_SYSCHAR follow and come back here
    return true;
}

static bool on_char(const MSG* msg) {
    if (s_pass_chars) return false;
    const wchar_t c = (wchar_t)msg->wParam;
    const u8 mods = key_mods();
    if (msg->message == WM_SYSCHAR && c == L' ' && mods == KMOD_ALT) return false;    // Alt+Space: window menu
    if (IS_HIGH_SURROGATE(c)) {
        s_high_surrogate = c;
        return true;
    }
    u32 cp = c;
    if (IS_LOW_SURROGATE(c)) {
        if (!s_high_surrogate) return true;
        cp = 0x10000u + (((u32)s_high_surrogate - 0xD800u) << 10) + ((u32)c - 0xDC00u);
    }
    s_high_surrogate = 0;
    TermTab* t = term_tabs_active();
    if (t && term_tab_is_live(t)) term_view_char(t, cp, mods);
    return true;
}

APP_MSG_HOOK(terminal_msg_hook) {
    const MSG* m = (const MSG*)msg;
    if (m->hwnd != (HWND)app_hwnd() || !terminal_keys_focused()) {
        if (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN) s_pass_chars = false;
        return false;
    }
    switch (m->message) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: return on_key(m);
        case WM_CHAR:
        case WM_SYSCHAR: return on_char(m);
        case WM_DEADCHAR:
        case WM_SYSDEADCHAR: return !s_pass_chars;
    }
    return false;
}
