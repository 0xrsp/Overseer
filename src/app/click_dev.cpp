// Dev driver for scripted GUI checks (DESIGN §13 dev variables): ADE_DEMO_CLICK=<step>[;<step>...] feeds mouse
// events to ImGui (not to the OS: the real cursor is never moved). While a script is set the window ignores real
// mouse messages, so a cursor passing over it can't interfere. Coordinates are client pixels, as in --shot
// screenshots. Steps:
//   <x>,<y>      left click (move, hover a moment, press, release)
//   r<x>,<y>     right click
//   m<x>,<y>     move only (hover)
//   s<x>,<y>,<n> move there and turn the wheel n notches (positive: up / away from the user)
//   w<ms>        wait
// The script starts 1.5 s after launch; each step leaves the app a few frames before the next.
#include "app/app.h"
#include "app/panel.h"
#include "core/timer.h"
#include "imgui.h"
#include <windows.h>
#include <stdlib.h>

namespace {
enum ClickPhase : u8 { CLICK_NEXT, CLICK_PRESS, CLICK_RELEASE };

struct ClickDev {
    bool active, done;      // active: a script was given (real mouse input is ignored from then on)
    bool started;
    char script[1024];
    u32 pos;
    u8 phase;               // ClickPhase
    int button;
    f64 next_at;
};
}  // namespace

static ClickDev s_click;

APP_HOOK(click_dev_init, HOOK_INIT) {
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_CLICK", s_click.script, sizeof(s_click.script));
    s_click.active = n > 0 && n < sizeof(s_click.script);
    s_click.done = !s_click.active;
}

APP_MSG_HOOK(click_dev_msg) {
    if (!s_click.active) return false;
    const UINT m = ((const MSG*)msg)->message;
    return (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || m == WM_MOUSELEAVE || (m >= WM_NCMOUSEMOVE && m <= WM_NCXBUTTONDBLCLK) ||
           m == WM_NCMOUSELEAVE || m == WM_MOUSEHOVER || m == WM_NCMOUSEHOVER;
}

static void wait_until(f64 at) {
    s_click.next_at = at;
    app_wake_in(at - timer_now() + 0.001);
}

// Parses the next step; false at the end of the script.
static bool next_step(f64 now) {
    const char* s = s_click.script + s_click.pos;
    while (*s == ';' || *s == ' ') ++s;
    if (!*s) return false;
    const char kind = (*s == 'r' || *s == 'm' || *s == 'w' || *s == 's') ? *s++ : 'l';
    char* end = nullptr;
    const f32 x = (f32)strtod(s, &end);
    f32 y = 0.0f, notches = 0.0f;
    if (kind != 'w' && *end == ',') y = (f32)strtod(end + 1, &end);
    if (kind == 's' && *end == ',') notches = (f32)strtod(end + 1, &end);
    while (*end && *end != ';') ++end;
    s_click.pos = (u32)(end - s_click.script);
    if (kind == 'w') {
        wait_until(now + x / 1000.0);
        return true;
    }
    ImGui::GetIO().AddMousePosEvent(x, y);
    if (kind == 's') ImGui::GetIO().AddMouseWheelEvent(0.0f, notches);
    else if (kind != 'm') {
        s_click.button = kind == 'r' ? ImGuiMouseButton_Right : ImGuiMouseButton_Left;
        s_click.phase = CLICK_PRESS;
    }
    wait_until(now + (kind == 'm' || kind == 's' ? 0.4 : 0.25));
    return true;
}

APP_HOOK(click_dev_frame, HOOK_FRAME) {
    if (s_click.done) return;
    const f64 now = timer_now();
    if (!s_click.started) {
        s_click.started = true;
        wait_until(now + 1.5);
        return;
    }
    if (now < s_click.next_at) {
        app_wake_in(s_click.next_at - now + 0.001);
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    switch (s_click.phase) {
        case CLICK_PRESS:
            io.AddMouseButtonEvent(s_click.button, true);
            s_click.phase = CLICK_RELEASE;
            wait_until(now + 0.15);
            break;
        case CLICK_RELEASE:
            io.AddMouseButtonEvent(s_click.button, false);
            s_click.phase = CLICK_NEXT;
            wait_until(now + 0.5);
            break;
        default:
            if (!next_step(now)) s_click.done = true;
            break;
    }
}
