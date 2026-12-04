#pragma once
// Self-registering UI pieces, so new panels never edit main_gui.cpp:
//
//     PANEL(draw_chat, "Chat", DOCK_CENTER) { ImGui::TextUnformatted("..."); }    // body runs inside Begin/End
//     APP_HOOK(accounts_frame, HOOK_FRAME) { ... }                                 // runs every frame, no window
//
// Panels are dockable ImGui windows placed into the default layout by their dock slot and listed in the View
// menu. HOOK_FRAME hooks draw floating windows / popups / modals; HOOK_INIT hooks run once after ImGui is up;
// HOOK_SHUTDOWN once before it goes down; HOOK_MENU hooks add top-level menus to the main menu bar.
#include "core/types.h"

enum PanelDock : u8 { DOCK_LEFT, DOCK_CENTER, DOCK_RIGHT, DOCK_BOTTOM, DOCK_FLOATING };

struct PanelReg {
    const char* title;          // unique; also the ImGui window name
    void (*draw)();
    u8 dock;                    // PanelDock
    bool open;                  // visible (View menu toggles it)
    bool default_closed;        // starts hidden
    PanelReg* next;
};
void panel_register(PanelReg* r);
PanelReg* panel_first();
PanelReg* panel_find(const char* title);
// Shows / focuses a panel (e.g. "Browser" when the agent opens a page).
void panel_focus(const char* title);

enum HookKind : u8 { HOOK_INIT, HOOK_FRAME, HOOK_MENU, HOOK_SHUTDOWN };
struct HookReg {
    const char* name;
    void (*fn)();
    u8 kind;
    HookReg* next;
};
void hook_register(HookReg* r);
void hooks_run(u8 kind);

// Raw Win32 messages (MSG*) before TranslateMessage / ImGui: return true to consume the message. For widgets that
// need keys ImGui doesn't model (the terminal: WM_KEYDOWN / WM_CHAR / WM_SYSKEYDOWN routing).
struct MsgHookReg {
    const char* name;
    bool (*fn)(const void* msg);
    MsgHookReg* next;
};
void msg_hook_register(MsgHookReg* r);
bool msg_hooks_run(const void* msg);
struct MsgHookAutoReg { MsgHookAutoReg(MsgHookReg* r) { msg_hook_register(r); } };
#define APP_MSG_HOOK(fn_name)                                                       \
    static bool fn_name(const void* msg);                                           \
    static MsgHookReg fn_name##_msghook = { #fn_name, fn_name, nullptr };           \
    static MsgHookAutoReg fn_name##_msghook_auto(&fn_name##_msghook);               \
    static bool fn_name(const void* msg)

struct PanelAutoReg { PanelAutoReg(PanelReg* r) { panel_register(r); } };
struct HookAutoReg { HookAutoReg(HookReg* r) { hook_register(r); } };

#define PANEL(fn_name, title, dock)                                                 \
    static void fn_name();                                                          \
    static PanelReg fn_name##_panel = { title, fn_name, dock, true, false, nullptr }; \
    static PanelAutoReg fn_name##_panel_auto(&fn_name##_panel);                     \
    static void fn_name()

#define PANEL_CLOSED(fn_name, title, dock)                                          \
    static void fn_name();                                                          \
    static PanelReg fn_name##_panel = { title, fn_name, dock, false, true, nullptr }; \
    static PanelAutoReg fn_name##_panel_auto(&fn_name##_panel);                     \
    static void fn_name()

#define APP_HOOK(fn_name, kind)                                                     \
    static void fn_name();                                                          \
    static HookReg fn_name##_hook = { #fn_name, fn_name, kind, nullptr };           \
    static HookAutoReg fn_name##_hook_auto(&fn_name##_hook);                        \
    static void fn_name()
