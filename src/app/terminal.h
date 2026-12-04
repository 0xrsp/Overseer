#pragma once
// Terminal panel ("Terminal", bottom dock): tabs of ConPTY terminals (user shells, harness sign-ins). UI thread only.
#include "core/types.h"

struct TermOpen {
    const char* title;              // tab title; null / "" = the shell's own title (OSC), else the program name
    const char* cmdline;            // UTF-8 command line; null / "" = the default shell (Git Bash, else PowerShell / cmd)
    const char* cwd;                // start folder; null / "" / missing = the user's profile folder
    const char* const* env;         // extra environment, "NAME=VALUE" each, over the inherited environment
    u32 env_count;
    bool close_on_exit;             // close the tab when the process ends (else "[process exited …]" + Enter / Esc)
};

// Opens a tab, makes it active and shows / focuses the Terminal panel. False when the request is malformed (bad env
// entry, too long) or the tab limit is reached; a process that fails to start still gets a tab showing the error.
bool terminal_open(const TermOpen* o);
// The default shell in `dir` (a project root; null / "" = the user's profile folder).
bool terminal_open_shell(const char* dir);
