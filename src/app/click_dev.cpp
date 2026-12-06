// Dev driver for scripted GUI checks (DESIGN §13 dev variables): ADE_DEMO_CLICK=<step>[;<step>...] feeds mouse
// events to ImGui (not to the OS: the real cursor is never moved). While a script is set the window ignores real
// mouse messages, so a cursor passing over it can't interfere. Coordinates are client pixels, as in --shot
// screenshots. Steps:
//   <x>,<y>      left click (move, hover a moment, press, release)
//   k<x>,<y>     Ctrl+left click
//   r<x>,<y>     right click
//   m<x>,<y>     move only (hover)
//   s<x>,<y>,<n> move there and turn the wheel n notches (positive: up / away from the user)
//   d<x>,<y>,<x1>,<y1>[,<ms>]  left drag from (x, y) to (x1, y1), held there ms before the release
//   c<x>,<y>     left double click
//   e            Escape key
//   w<ms>        wait
// The script starts 1.5 s after launch; each step leaves the app a few frames before the next.
#include "app/app.h"
#include "app/panel.h"
#include "zc/timer.h"
#include "project/paths.h"
#include "imgui.h"
#include <windows.h>
#include <stdlib.h>

namespace {
enum ClickPhase : u8 { CLICK_NEXT, CLICK_PRESS, CLICK_RELEASE, CLICK_DRAG, CLICK_ESC_RELEASE };

constexpr u32 DRAG_STEPS = 12;

struct ClickDev {
    bool active, done;      // active: a script was given (real mouse input is ignored from then on)
    bool started;
    char script[1024];
    u32 pos;
    u8 phase;               // ClickPhase
    int button;
    bool ctrl;
    u32 clicks;             // presses left in this step (2: double click)
    f32 x0, y0, x1, y1;     // drag
    f32 hold;               // seconds at the end of a drag
    u32 drag_step;
    f64 next_at;
};
}  // namespace

static ClickDev s_click;

APP_HOOK(click_dev_init, HOOK_INIT) {
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_CLICK", s_click.script, sizeof(s_click.script));
    s_click.active = n > 0 && n < sizeof(s_click.script) && paths_scratch();     // --data-dir runs only: it can click "Allow"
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
    const char kind = (*s == 'r' || *s == 'm' || *s == 'w' || *s == 's' || *s == 'd' || *s == 'c' || *s == 'k' || *s == 'e') ? *s++ : 'l';
    if (kind == 'e') {
        while (*s && *s != ';') ++s;
        s_click.pos = (u32)(s - s_click.script);
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
        s_click.phase = CLICK_ESC_RELEASE;
        wait_until(now + 0.08);
        return true;
    }
    char* end = nullptr;
    const f32 x = (f32)strtod(s, &end);
    f32 y = 0.0f, notches = 0.0f, x1 = 0.0f, y1 = 0.0f, hold = 0.0f;
    if (kind != 'w' && *end == ',') y = (f32)strtod(end + 1, &end);
    if (kind == 's' && *end == ',') notches = (f32)strtod(end + 1, &end);
    if (kind == 'd' && *end == ',') x1 = (f32)strtod(end + 1, &end);
    if (kind == 'd' && *end == ',') y1 = (f32)strtod(end + 1, &end);
    if (kind == 'd' && *end == ',') hold = (f32)strtod(end + 1, &end) / 1000.0f;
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
        s_click.ctrl = kind == 'k';
        s_click.phase = CLICK_PRESS;
        s_click.clicks = kind == 'c' ? 2 : 1;
        s_click.drag_step = kind == 'd' ? 1 : 0;
        s_click.x0 = x;
        s_click.y0 = y;
        s_click.x1 = x1;
        s_click.y1 = y1;
        s_click.hold = hold;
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
            if (s_click.ctrl) {
                io.AddKeyEvent(ImGuiMod_Ctrl, true);
                io.AddKeyEvent(ImGuiKey_LeftCtrl, true);
            }
            io.AddMouseButtonEvent(s_click.button, true);
            s_click.phase = s_click.drag_step ? CLICK_DRAG : CLICK_RELEASE;
            wait_until(now + (s_click.clicks > 1 ? 0.03 : 0.15));
            break;
        case CLICK_DRAG: {
            const f32 k = (f32)s_click.drag_step / DRAG_STEPS;
            io.AddMousePosEvent(s_click.x0 + (s_click.x1 - s_click.x0) * k, s_click.y0 + (s_click.y1 - s_click.y0) * k);
            const bool last = ++s_click.drag_step > DRAG_STEPS;
            if (last) s_click.phase = CLICK_RELEASE;
            wait_until(now + 0.03 + (last ? s_click.hold : 0.0f));
            break;
        }
        case CLICK_RELEASE:
            io.AddMouseButtonEvent(s_click.button, false);
            if (s_click.ctrl) {
                io.AddKeyEvent(ImGuiKey_LeftCtrl, false);
                io.AddKeyEvent(ImGuiMod_Ctrl, false);
                s_click.ctrl = false;
            }
            if (--s_click.clicks) {
                s_click.phase = CLICK_PRESS;
                wait_until(now + 0.03);
            } else {
                s_click.phase = CLICK_NEXT;
                wait_until(now + 0.5);
            }
            break;
        case CLICK_ESC_RELEASE:
            io.AddKeyEvent(ImGuiKey_Escape, false);
            s_click.phase = CLICK_NEXT;
            wait_until(now + 0.5);
            break;
        default:
            if (!next_step(now)) s_click.done = true;
            break;
    }
}
