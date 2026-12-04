// ImGui input → CEF events for the browser view. We can't hook the window procedure, so keys come from ImGui's
// key state (pressed / released per frame, ImGui's own key repeat) mapped back to virtual keys, and text from
// io.InputQueueCharacters. Known limits: no IME composition (committed text from the IME arrives as characters),
// dead keys arrive as their composed characters, key events of one frame are sent grouped (downs, chars, ups).
#include "app/cef_internal.h"
#include "core/timer.h"
#include "imgui.h"
#include <windows.h>

ImGuiKey ImGui_ImplWin32_KeyEventToImGuiKey(WPARAM wParam, LPARAM lParam);

static int s_vk[ImGuiKey_NamedKey_COUNT];         // ImGuiKey → VK, 0 = none
static bool s_vk_built;
static bool s_mouse_inside, s_capture[3];
static f32 s_last_x = -1, s_last_y = -1;

static void build_vk_map() {
    s_vk_built = true;
    for (int vk = 1; vk < 255; ++vk) {
        const UINT sc = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
        const ImGuiKey k = ImGui_ImplWin32_KeyEventToImGuiKey((WPARAM)vk, (LPARAM)(sc << 16));
        if (k < ImGuiKey_NamedKey_BEGIN || k >= ImGuiKey_NamedKey_END) continue;
        int& slot = s_vk[k - ImGuiKey_NamedKey_BEGIN];
        if (!slot) slot = vk;
    }
    // Chromium wants the generic modifier codes (left / right goes in the flags).
    s_vk[ImGuiKey_LeftShift - ImGuiKey_NamedKey_BEGIN] = s_vk[ImGuiKey_RightShift - ImGuiKey_NamedKey_BEGIN] = VK_SHIFT;
    s_vk[ImGuiKey_LeftCtrl - ImGuiKey_NamedKey_BEGIN] = s_vk[ImGuiKey_RightCtrl - ImGuiKey_NamedKey_BEGIN] = VK_CONTROL;
    s_vk[ImGuiKey_LeftAlt - ImGuiKey_NamedKey_BEGIN] = s_vk[ImGuiKey_RightAlt - ImGuiKey_NamedKey_BEGIN] = VK_MENU;
    s_vk[ImGuiKey_KeypadEnter - ImGuiKey_NamedKey_BEGIN] = VK_RETURN;
}

static u32 modifiers(bool mouse) {
    const ImGuiIO& io = ImGui::GetIO();
    u32 m = 0;
    if (io.KeyShift) m |= EVENTFLAG_SHIFT_DOWN;
    if (io.KeyCtrl) m |= EVENTFLAG_CONTROL_DOWN;
    if (io.KeyAlt) m |= EVENTFLAG_ALT_DOWN;
    if (GetKeyState(VK_CAPITAL) & 1) m |= EVENTFLAG_CAPS_LOCK_ON;
    if (GetKeyState(VK_NUMLOCK) & 1) m |= EVENTFLAG_NUM_LOCK_ON;
    if (mouse) {
        if (io.MouseDown[0]) m |= EVENTFLAG_LEFT_MOUSE_BUTTON;
        if (io.MouseDown[1]) m |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
        if (io.MouseDown[2]) m |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
    }
    return m;
}

static bool extended_vk(int vk) {
    switch (vk) {
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_RCONTROL: case VK_RMENU:
            return true;
    }
    return false;
}

static void send_key(cef_browser_host_t* h, cef_key_event_type_t type, int vk, u16 ch, u32 mods, ImGuiKey k) {
    cef_key_event_t e = {};
    e.size = sizeof(e);
    e.type = type;
    e.modifiers = mods;
    if (k == ImGuiKey_LeftShift || k == ImGuiKey_LeftCtrl || k == ImGuiKey_LeftAlt) e.modifiers |= EVENTFLAG_IS_LEFT;
    if (k == ImGuiKey_RightShift || k == ImGuiKey_RightCtrl || k == ImGuiKey_RightAlt) e.modifiers |= EVENTFLAG_IS_RIGHT;
    if (k >= ImGuiKey_Keypad0 && k <= ImGuiKey_KeypadEqual) e.modifiers |= EVENTFLAG_IS_KEY_PAD;
    if (type == KEYEVENT_CHAR) {
        e.windows_key_code = ch;
        e.character = e.unmodified_character = (char16_t)ch;
    } else {
        e.windows_key_code = vk;
        // lParam layout of WM_KEYDOWN / WM_KEYUP: Chromium derives DOM `code` from the scan code.
        u32 lp = 1 | (MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC) << 16);
        if (extended_vk(vk) || k == ImGuiKey_KeypadEnter || k == ImGuiKey_RightCtrl || k == ImGuiKey_RightAlt) lp |= 1u << 24;
        if (type == KEYEVENT_KEYUP) lp |= 0xC0000000u;
        e.native_key_code = (int)lp;
    }
    e.is_system_key = (mods & EVENTFLAG_ALT_DOWN) && !(mods & EVENTFLAG_CONTROL_DOWN);
    h->send_key_event(h, &e);
}

static void keyboard(CefTab* t) {
    if (!s_vk_built) build_vk_map();
    ImGuiIO& io = ImGui::GetIO();
    cef_browser_host_t* h = t->host;
    bool any = false;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
        const int vk = s_vk[k - ImGuiKey_NamedKey_BEGIN];
        if (!vk || !ImGui::IsKeyPressed((ImGuiKey)k, true)) continue;
        send_key(h, KEYEVENT_RAWKEYDOWN, vk, 0, modifiers(false), (ImGuiKey)k);
        // Enter's character (form submission / newline) is synthesized: ImGui may not queue '\r'.
        if (vk == VK_RETURN) send_key(h, KEYEVENT_CHAR, 0, '\r', modifiers(false), (ImGuiKey)k);
        any = true;
    }
    for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
        u32 cp = (u32)io.InputQueueCharacters[i];
        if (cp < 0x20 || cp == 0x7F) continue;      // control characters come with their key-down
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            send_key(h, KEYEVENT_CHAR, 0, (u16)(0xD800 + (cp >> 10)), modifiers(false), ImGuiKey_None);
            send_key(h, KEYEVENT_CHAR, 0, (u16)(0xDC00 + (cp & 0x3FF)), modifiers(false), ImGuiKey_None);
        } else {
            send_key(h, KEYEVENT_CHAR, 0, (u16)cp, modifiers(false), ImGuiKey_None);
        }
        any = true;
    }
    io.InputQueueCharacters.resize(0);
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
        const int vk = s_vk[k - ImGuiKey_NamedKey_BEGIN];
        if (!vk || !ImGui::IsKeyReleased((ImGuiKey)k)) continue;
        send_key(h, KEYEVENT_KEYUP, vk, 0, modifiers(false), (ImGuiKey)k);
        any = true;
    }
    if (any) t->last_user_input = timer_now();
}

static void mouse(CefTab* t, const CefViewInput* in) {
    const ImGuiIO& io = ImGui::GetIO();
    cef_browser_host_t* h = t->host;
    const f32 s = cef_view_scale();
    cef_mouse_event_t e = {};
    e.x = (int)((io.MousePos.x - in->x) / s);
    e.y = (int)((io.MousePos.y - in->y) / s);
    e.modifiers = modifiers(true);
    const bool captured = s_capture[0] || s_capture[1] || s_capture[2];
    const bool moved = io.MousePos.x != s_last_x || io.MousePos.y != s_last_y;
    if (in->hovered || captured) {
        if (moved || !s_mouse_inside) h->send_mouse_move_event(h, &e, 0);
        s_mouse_inside = true;
    } else if (s_mouse_inside) {
        h->send_mouse_move_event(h, &e, 1);
        s_mouse_inside = false;
    }
    s_last_x = io.MousePos.x;
    s_last_y = io.MousePos.y;
    const cef_mouse_button_type_t btn[3] = { MBT_LEFT, MBT_RIGHT, MBT_MIDDLE };     // ImGui order: left, right, middle
    for (int b = 0; b < 3; ++b) {
        if (in->hovered && ImGui::IsMouseClicked(b)) {
            int clicks = io.MouseClickedCount[b];
            if (clicks < 1) clicks = 1;
            if (clicks > 3) clicks = 3;
            h->send_mouse_click_event(h, &e, btn[b], 0, clicks);
            s_capture[b] = true;
            t->last_user_input = timer_now();
        }
        if (s_capture[b] && ImGui::IsMouseReleased(b)) {
            h->send_mouse_click_event(h, &e, btn[b], 1, io.MouseClickedLastCount[b] > 0 ? io.MouseClickedLastCount[b] : 1);
            s_capture[b] = false;
        }
    }
    if (in->hovered && (io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f)) {
        // ImGui: +y = away from the user, +x = left (Win32 delta negated); CEF wants Win32 wheel deltas.
        h->send_mouse_wheel_event(h, &e, (int)(-io.MouseWheelH * WHEEL_DELTA), (int)(io.MouseWheel * WHEEL_DELTA));
        t->last_user_input = timer_now();
    }
}

void cef_input_frame(CefTab* t, const CefViewInput* in) {
    if (!t || !t->host) return;
    mouse(t, in);
    if (in->focused) keyboard(t);
}

void cef_input_focus(CefTab* t, bool focused) {
    if (t && t->host) t->host->set_focus(t->host, focused ? 1 : 0);
    if (!focused) s_capture[0] = s_capture[1] = s_capture[2] = false;
}

int cef_input_imgui_cursor(int c) {
    switch (c) {
        case CT_HAND: return ImGuiMouseCursor_Hand;
        case CT_IBEAM: case CT_VERTICALTEXT: return ImGuiMouseCursor_TextInput;
        case CT_WAIT: return ImGuiMouseCursor_Wait;
        case CT_PROGRESS: return ImGuiMouseCursor_Progress;
        case CT_EASTRESIZE: case CT_WESTRESIZE: case CT_EASTWESTRESIZE: case CT_COLUMNRESIZE: return ImGuiMouseCursor_ResizeEW;
        case CT_NORTHRESIZE: case CT_SOUTHRESIZE: case CT_NORTHSOUTHRESIZE: case CT_ROWRESIZE: return ImGuiMouseCursor_ResizeNS;
        case CT_NORTHEASTRESIZE: case CT_SOUTHWESTRESIZE: case CT_NORTHEASTSOUTHWESTRESIZE: return ImGuiMouseCursor_ResizeNESW;
        case CT_NORTHWESTRESIZE: case CT_SOUTHEASTRESIZE: case CT_NORTHWESTSOUTHEASTRESIZE: return ImGuiMouseCursor_ResizeNWSE;
        case CT_MOVE: case CT_MIDDLEPANNING: case CT_GRAB: case CT_GRABBING: return ImGuiMouseCursor_ResizeAll;
        case CT_NOTALLOWED: case CT_NODROP: case CT_DND_NONE: return ImGuiMouseCursor_NotAllowed;
        case CT_NONE: return ImGuiMouseCursor_None;
    }
    return ImGuiMouseCursor_Arrow;
}
