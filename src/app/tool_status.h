#pragma once
// Programs the app relies on (DESIGN.md §11): the bundled ones in <exe dir>\bin (rg, fd, jq, python), Git for
// Windows (Git Bash = the agent shell), the harness CLIs (claude, codex, agy) and the on-demand runtimes (node, uv).
// tool_status_refresh() finds them and asks each for `--version` on a background thread (only when a window asks:
// nothing runs at start-up). UI thread API; rows are copied out under a lock.
//
// Windows: "Bundled tools and agents" (tool_status_ui.cpp) and "Setup" (first_run.cpp), both under Help.
#include "core/types.h"

enum ToolGroup : u8 { TG_BUNDLED, TG_GIT, TG_HARNESS, TG_RUNTIME, TG_COUNT };
enum ToolState : u8 { TS_UNCHECKED, TS_BUNDLED, TS_FOUND, TS_MISSING };

struct ToolInfo {
    const char* name;           // "rg"
    const char* title;          // "ripgrep"
    const char* what;           // one line: why the app wants it
    const char* url;            // homepage / install docs
    const char* install;        // install command for a terminal, or null
    u8 group;                   // ToolGroup
    u8 state;                   // ToolState
    bool version_pending;       // the --version run hasn't finished yet
    char path[512];
    char version[96];           // first line of `--version`, "" when unknown
};

constexpr u32 TOOL_STATUS_MAX = 16;

// Starts a probe on a worker thread; ignored while one is running. Rows keep their last result until replaced.
void tool_status_refresh();
bool tool_status_busy();
u32 tool_status_count();
void tool_status_get(u32 i, ToolInfo* out);
// <exe dir>\bin when it exists.
bool tool_bundled_bin_dir(char* out, u32 cap);

// Git for Windows' bash.exe (gitbash_find), or the ADE_DEMO_NO_GIT=1 dev variable pretending it is missing.
bool tool_git_bash(char* out, u32 cap);
// Runs `cmd /k <command>` in a new console window (user-initiated installs such as winget). False + message on error.
bool tool_run_in_console(const char* command, const char* title, char* err, u32 cap);

void tool_status_open();        // the "Bundled tools and agents" window
void tool_draw_state(const ToolInfo* t);    // "bundled" / "installed" / "not found" label (UI thread)
void first_run_open();          // the "Setup" window
