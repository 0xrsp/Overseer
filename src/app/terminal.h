#pragma once
// Terminal panel ("Terminal", a tab of the side panel): sane-win-term's tabbed terminal as a library
// (third_party/sane-win-term, include/sane_term.h). User shells, harness sign-ins. UI thread only.
#include "zc/types.h"

struct TermOpen {
    const char* title;              // tab title; null / "" = the program's own title (OSC), else its name
    const char* cmdline;            // UTF-8 command line; null / "" = the default shell (env is then ignored)
    const char* cwd;                // start folder; null / "" / missing = the user's profile folder
    const char* const* env;         // extra environment, "NAME=VALUE" each, over the inherited environment
    u32 env_count;
    bool close_on_exit;             // close the tab when the process ends (else "[process exited …]" + Enter / Esc)
};

// Opens a tab, makes it active and shows / focuses the Terminal panel. False when the request is malformed (bad env
// entry, too long) or the tab limit is reached; a process that fails to start still gets a tab showing the error.
bool terminal_open(const TermOpen* o);
// The default shell in `dir` (null / "" = the terminal's default folder: the active project's root).
bool terminal_open_shell(const char* dir);
// A terminal profile ("cmd", "powershell", "pwsh", "git-bash", "wsl"; unknown = the default shell) in `dir` (null /
// "" = the default folder). Returns the tab id (sane_term.h), 0 on failure.
u32 terminal_open_profile(const char* profile, const char* dir);
// "Run in terminal" for a shell code block (app/terminal_run.cpp): `shell` = RunShell (shell/run_code.h). Opens that
// shell in a new tab in the active chat's folder and types the block into it once its prompt is up. False (with a
// toast) when the shell isn't installed or the block is refused.
bool terminal_run_code(u8 shell, const char* code, u32 len);

// Dev drivers (terminal_dev.cpp, ADE_TERM_* variables): once per frame, and inside the panel window.
void terminal_dev_frame();
void terminal_dev_panel();
