// Dev drivers for scripted screenshots (DESIGN §13 dev variables):
//   ADE_TERM_CMD=<cmdline>|shell   opens a terminal tab at start-up (shell = the default shell)
//   ADE_TERM_DIR=<folder>          its start folder (default: home)
//   ADE_TERM_ENV=<NAME=VALUE>      one environment extra (with a <cmdline>)
//   ADE_TERM_TYPE=<text>           typed once the program printed something; escapes \r \n \t \e \\, and \p = pause
//                                  0.8 s (lets a command finish before the next one)
//   ADE_TERM_SELECT=all|<r0>,<c0>,<r1>,<c1>   selection (screen rows / cols) once typing is done
//   ADE_TERM_KEYS=<keys>           then posted to the window as key messages (exercises the keyboard routing)
//   ADE_TERM_HEIGHT=<0.2..0.9>     share of its dock split the Terminal panel gets (bigger screenshots)
#include "app/app.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "app/terminal.h"
#include "zc/timer.h"
#include "sane_term.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct DevState {
    bool started, done;
    u32 tab_id;
    char type[2048];
    u32 type_pos;
    f64 next_at;
    char select[64];
    char keys[256];
    u32 keys_pos;
    f64 typed_at;           // typing finished
    f64 give_up_at;         // no prompt by then (the tab ended or never printed): stop
};
}  // namespace

static DevState s_dev;

static bool env8(const char* name, char* out, u32 cap) {
    const DWORD n = GetEnvironmentVariableA(name, out, cap);
    if (n == 0 || n >= cap) {
        out[0] = 0;
        return false;
    }
    return true;
}

// Types the next run of ADE_TERM_TYPE up to a pause (or the end).
static void type_step(u32 tab, f64 now) {
    char out[2048];
    u32 n = 0;
    const char* s = s_dev.type;
    u32 i = s_dev.type_pos;
    bool pause = false;
    while (s[i] && n + 1 < sizeof(out) && !pause) {
        char c = s[i++];
        if (c == '\\' && s[i]) {
            const char e = s[i++];
            if (e == 'p') { pause = true; continue; }
            c = e == 'r' ? '\r' : e == 'n' ? '\n' : e == 't' ? '\t' : e == 'e' ? '\x1b' : e;
        }
        out[n++] = c;
    }
    s_dev.type_pos = i;
    if (n) sane::send_input(tab, out, n);
    s_dev.next_at = now + 0.8;
    if (!s[i]) s_dev.typed_at = now;
    app_wake_in(0.81);
}

// Posts key messages to the main window as if typed (through the message hook, TranslateMessage, WM_CHAR): letters,
// digits, space and punctuation of the current layout; "\r" = Enter, "\t" = Tab, "\b" = Backspace, "\e" = Escape,
// "\u" / "\d" / "\l" / "\R" = arrow keys.
static void post_key(HWND hwnd, u32 vk) {
    const LPARAM scan = (LPARAM)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16;
    PostMessageW(hwnd, WM_KEYDOWN, vk, 1 | scan);
    PostMessageW(hwnd, WM_KEYUP, vk, 1 | scan | (1u << 30) | (1u << 31));
}

// One key per call (frame): posted keys would otherwise queue ahead of the WM_CHARs TranslateMessage posts, unlike
// real keyboard input (which has a lower priority than posted messages). Returns false when all were sent.
static bool post_keys() {
    HWND hwnd = (HWND)app_hwnd();
    for (const char* s = s_dev.keys + s_dev.keys_pos; *s; ++s) {
        u32 vk = 0;
        if (*s == '\\' && s[1]) {
            const char e = *++s;
            vk = e == 'r' ? VK_RETURN : e == 't' ? VK_TAB : e == 'b' ? VK_BACK : e == 'e' ? VK_ESCAPE : e == 'u' ? VK_UP
               : e == 'd' ? VK_DOWN : e == 'l' ? VK_LEFT : e == 'R' ? VK_RIGHT : 0;
        } else {
            // Only keys typed without modifiers (GetKeyState can't be faked for Shift / Ctrl / Alt).
            const SHORT k = VkKeyScanW((wchar_t)(u8)*s);
            if (k != -1 && !(k & 0x0700)) vk = (u32)(k & 0xFF);
        }
        if (vk) {
            post_key(hwnd, vk);
            s_dev.keys_pos = (u32)(s + 1 - s_dev.keys);
            app_wake_in(0.03);
            return true;
        }
    }
    s_dev.keys_pos = (u32)strlen(s_dev.keys);
    return false;
}

static void apply_select(u32 tab) {
    if (!strcmp(s_dev.select, "all")) {
        sane::select_all(tab);
        return;
    }
    u32 r0, c0, r1, c1;
    if (sscanf(s_dev.select, "%u,%u,%u,%u", &r0, &c0, &r1, &c1) == 4) sane::select_cells(tab, r0, c0, r1, c1);
}

void terminal_dev_panel() {
    static i32 frames_left = -1;
    static f32 share;
    if (frames_left < 0) {
        char v[16];
        share = env8("ADE_TERM_HEIGHT", v, sizeof(v)) ? (f32)atof(v) : 0.0f;
        frames_left = share >= 0.2f && share <= 0.9f ? 3 : 0;
    }
    if (!frames_left) return;
    --frames_left;      // a few frames: the dock layout settles after the first ones
    ImGuiDockNode* n = ImGui::GetWindowDockNode();
    ImGuiDockNode* parent = n ? n->ParentNode : nullptr;
    if (!parent || !parent->IsSplitNode() || parent->SplitAxis != ImGuiAxis_Y) return;
    ImGuiDockNode* other = parent->ChildNodes[0] == n ? parent->ChildNodes[1] : parent->ChildNodes[0];
    const f32 h = parent->Size.y;
    n->SizeRef.y = h * share;
    other->SizeRef.y = h - n->SizeRef.y;
    app_wake();
}

void terminal_dev_frame() {
    if (s_dev.done) return;
    const f64 now = timer_now();
    if (!s_dev.started) {
        s_dev.started = true;
        char cmd[2048], dir[1024];
        if (!env8("ADE_TERM_CMD", cmd, sizeof(cmd))) {
            s_dev.done = true;
            return;
        }
        env8("ADE_TERM_DIR", dir, sizeof(dir));
        env8("ADE_TERM_TYPE", s_dev.type, sizeof(s_dev.type));
        env8("ADE_TERM_SELECT", s_dev.select, sizeof(s_dev.select));
        env8("ADE_TERM_KEYS", s_dev.keys, sizeof(s_dev.keys));
        bool ok;
        if (!strcmp(cmd, "shell")) ok = terminal_open_shell(dir);
        else {
            char env[512];
            const char* envs[1] = { env };
            TermOpen o = {};
            o.cmdline = cmd;
            o.cwd = dir;
            o.env = envs;
            o.env_count = env8("ADE_TERM_ENV", env, sizeof(env)) ? 1 : 0;
            ok = terminal_open(&o);
        }
        s_dev.tab_id = ok ? sane::active_tab() : 0;
        if (!s_dev.tab_id) {
            s_dev.done = true;
            return;
        }
        s_dev.next_at = now + 0.3;
        s_dev.give_up_at = now + 15.0;
        app_wake_in(0.3);
        return;
    }
    const u32 t = s_dev.tab_id;
    if (s_dev.type[s_dev.type_pos]) {
        if (now < s_dev.next_at) return;
        if (s_dev.type_pos == 0 && !sane::tab_has_output(t)) {     // wait for the prompt
            if (now > s_dev.give_up_at) {
                s_dev.done = true;
                return;
            }
            s_dev.next_at = now + 0.1;
            app_wake_in(0.1);
            return;
        }
        type_step(t, now);
        return;
    }
    if (s_dev.select[0] || s_dev.keys[0]) {
        if (s_dev.typed_at != 0.0 && now < s_dev.typed_at + 0.8) {
            app_wake_in(s_dev.typed_at + 0.8 - now);
            return;
        }
        if (s_dev.select[0] && !s_dev.keys_pos) apply_select(t);
        if (post_keys()) return;
    }
    s_dev.done = true;
}
