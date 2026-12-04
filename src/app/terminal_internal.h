#pragma once
// Shared by the terminal panel files (terminal_panel.cpp, terminal_keys.cpp, terminal_dev.cpp). UI thread only.
#include "app/terminal_tabs.h"
#include "shell/shells.h"

// Shells on this machine (detected once; Git Bash honours the agent-shell override in the settings).
const ShellList* terminal_shells();
// Folder new shells start in: the active session's project root, else the user's profile folder.
void terminal_default_dir(char* out, u32 cap);
// Opens `shell` in `dir` (null / "" = terminal_default_dir).
bool terminal_open_profile(const ShellProfile* shell, const char* dir);

// Keyboard: the terminal view had keyboard focus in the last frame (terminal_panel sets it while drawing).
void terminal_keys_set_focus(bool focused);
bool terminal_keys_focused();

// Dev drivers (terminal_dev.cpp): ADE_TERM_* variables, run once per frame.
void terminal_dev_frame();
void terminal_dev_panel();      // inside the panel window (ADE_TERM_HEIGHT)
