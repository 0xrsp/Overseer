#pragma once
// App shell (app/shell.cpp): the main window's chrome and fixed layout, instead of ImGui docking.
//
//   ┌ title bar: app mark · menus · breadcrumb (project / session) · zoom pill · tasks · caption buttons ┐
//   │ sidebar (DOCK_LEFT, on the page color) │ center card (DOCK_CENTER)       │ side card: tabs (DOCK_RIGHT) │
//   │   + Accounts / Settings rows           ├─────────────────────────────────┤                              │
//   │                                        │ bottom card (DOCK_BOTTOM)       │                              │
//
// The side card holds Browser / Changes / Files / Terminal as tabs; the bottom card only appears for DOCK_BOTTOM panels (none
// now). Panels stay ImGui windows named by their title (focus / IsWindowFocused keep working), placed every frame without
// decorations behind every floating window. The sidebar is always shown, the side card can be hidden (title-bar
// button, Ctrl+Alt+B); splitters between the areas resize them; sizes and selected tabs are saved in the layout ini. Interface zoom: Ctrl+= / Ctrl+- / Ctrl+0 (g_config.ui_zoom, applied by settings_ui).
#include "zc/types.h"

struct PanelReg;

void shell_init();                      // after ImGui::CreateContext, before the first frame (ini handler)
void shell_draw();                      // every frame: title bar, sidebar, cards, panels (before HOOK_FRAME)
void shell_reveal(PanelReg* p);         // shows the panel's area, selects its tab, focuses it next frame
void shell_reset_layout();

// Main window chrome, called from the window procedure. Client coordinates in pixels.
f32 shell_title_height();               // pixels (0 before the first frame)
i32 shell_hit_test(i32 x, i32 y);       // HTCAPTION / HTTOP / HTTOPLEFT / HTTOPRIGHT / HTMAXBUTTON / HTCLIENT
