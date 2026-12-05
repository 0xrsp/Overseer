#pragma once
// Pop-out native Win32 OS window hosting multi-tab text / markdown editing (app/editor_window.cpp).
// Shares the main D3D11 device and ImFontAtlas with main_gui.cpp; owns its own HWND, swapchain, and ImGuiContext.
#include "zc/types.h"

// Opens `path` in the pop-out editor window (focuses an existing tab if already open, jumps to 1-based `line`
// when line > 0). Returns false if the file is unsupported, binary, too large, or unreadable.
bool editor_open_file(const char* path, u32 line = 0);

// True when the pop-out editor window exists, is visible, not minimized, and not occluded.
bool editor_window_visible();
// True when the pop-out editor window exists (even if minimized).
bool editor_window_open();
// Renders one frame of the pop-out editor window (switches ImGuiContext and restores the caller's context).
void editor_window_render();
// Re-applies Overseer's current theme / zoom / font size to the editor window and its title bar.
void editor_window_theme_changed();
// Closes and destroys the editor window and its ImGuiContext (must be called before the main ImGuiContext is destroyed).
void editor_window_shutdown();
// True if any open editor tab has unsaved modifications.
bool editor_has_unsaved();
