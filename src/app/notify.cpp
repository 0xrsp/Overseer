// Session notifications (app/notify.h): state transitions per open session -> attention marks + taskbar flash.
#include "app/notify.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include <windows.h>

namespace {
struct Watch {
    const AgentSession* s;
    u8 state;
    bool attention;
};
}  // namespace

static Watch s_watch[APP_SESSIONS_MAX];
static u32 s_watch_count;

bool notify_attention(const AgentSession* s) {
    for (u32 i = 0; i < s_watch_count; ++i)
        if (s_watch[i].s == s) return s_watch[i].attention;
    return false;
}

static bool busy(u8 st) { return st == SS_STREAMING || st == SS_TOOLS || st == SS_RETRY_WAIT; }

static void flash_taskbar() {
    FLASHWINFO f = { sizeof(f) };
    f.hwnd = (HWND)app_hwnd();
    f.dwFlags = FLASHW_ALL | FLASHW_TIMERNOFG;      // until the window comes to the foreground
    if (f.hwnd) FlashWindowEx(&f);
}

APP_HOOK(notify_frame, HOOK_FRAME) {
    Watch next[APP_SESSIONS_MAX];
    u32 n = 0;
    const bool active_window = app_window_active();
    const AgentSession* shown = state_active_session();
    bool flash = false;
    for (u32 i = 0; i < g_sessions.count && n < APP_SESSIONS_MAX; ++i) {
        AgentSession* s = g_sessions.open[i].s;
        sess_lock_read(s);
        const SessStatus* st = sess_status(s);
        const u8 state = st ? st->state : (u8)SS_IDLE;
        sess_unlock_read(s);
        Watch w = { s, state, false };
        bool known = false;
        for (u32 k = 0; k < s_watch_count; ++k)
            if (s_watch[k].s == s) {
                w.attention = s_watch[k].attention;
                const u8 prev = s_watch[k].state;
                const bool finished = busy(prev) && (state == SS_IDLE || state == SS_ERROR);
                const bool waiting = (state == SS_PERMISSION || state == SS_QUESTION) && prev != state;
                if (finished || waiting) {
                    if (!active_window) flash = true;
                    if (!active_window || s != shown) w.attention = true;
                }
                known = true;
                break;
            }
        if (!known) w.attention = false;           // just opened: nothing to report yet
        if (active_window && s == shown) w.attention = false;
        next[n++] = w;
    }
    for (u32 i = 0; i < n; ++i) s_watch[i] = next[i];
    s_watch_count = n;
    if (flash) flash_taskbar();
}
