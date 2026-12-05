// "Run in terminal" for shell code blocks (terminal.h, shell/run_code.h): opens the block's shell in a new terminal
// tab in the active chat's folder and types the block into it once the shell has printed something (its prompt),
// so it runs as if the user typed it: history, the shell's own profile, continuation prompts.
#include "app/terminal.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/toast.h"
#include "app/tool_status.h"
#include "shell/run_code.h"
#include "zc/proc.h"
#include "zc/timer.h"
#include "sane_term.h"
#include <stdio.h>
#include <stdlib.h>

namespace {
struct PendingRun {
    u32 tab;                // 0 = free slot
    char* input;            // malloc'ed keystrokes
    u32 len;
    f64 opened_at, output_at;       // output_at: first output seen (0 = none yet)
};
}  // namespace

constexpr u32 PENDING_MAX = 4;
constexpr f64 SETTLE = 0.5;         // after the first output: the prompt is up (type-ahead would work too, but echoes)
constexpr f64 GIVE_UP = 15.0;       // no output by then: type anyway (the console buffers it)

static PendingRun s_pending[PENDING_MAX];

static void drop(PendingRun* p) {
    free(p->input);
    *p = {};
}

// The terminal profile for a shell; false (with a toast) when it isn't installed.
static bool profile_for(u8 shell, const char** profile) {
    char exe[1024];
    switch (shell) {
        case RUN_BASH:
            if (!tool_git_bash(exe, sizeof(exe))) {
                toast_show("Git Bash isn't installed: install Git for Windows to run bash blocks.", nullptr);
                return false;
            }
            *profile = "git-bash";
            return true;
        case RUN_PWSH: *profile = proc_find_exe("pwsh.exe", exe, sizeof(exe)) ? "pwsh" : "powershell"; return true;
        case RUN_POWERSHELL: *profile = "powershell"; return true;
        case RUN_CMD: *profile = "cmd"; return true;
        default: return false;
    }
}

bool terminal_run_code(u8 shell, const char* code, u32 len) {
    const char* profile = nullptr;
    if (!profile_for(shell, &profile)) return false;
    PendingRun* slot = nullptr;
    for (PendingRun& p : s_pending)
        if (!p.tab) { slot = &p; break; }
    if (!slot) {
        toast_show("Still opening the previous terminal tabs.", nullptr);
        return false;
    }
    const u32 cap = RUN_CODE_MAX * 4 + 1;
    char* input = (char*)malloc(cap);
    if (!input) return false;
    u32 n = 0;
    const u8 refusal = run_code_input(code, len, input, cap, &n);
    if (refusal != RUN_OK) {
        free(input);
        toast_show(run_refusal_text(refusal), nullptr);
        return false;
    }
    char dir[1024] = "";
    const i32 a = g_sessions.active;
    if (a >= 0 && (u32)a < g_sessions.count) state_session_root(g_sessions.open[a].project, g_sessions.open[a].id, false, dir, sizeof(dir));
    const u32 tab = terminal_open_profile(profile, dir);
    if (!tab) {
        free(input);
        toast_show("Couldn't open a terminal tab.", nullptr);
        return false;
    }
    slot->tab = tab;
    slot->input = input;
    slot->len = n;
    slot->opened_at = timer_now();
    slot->output_at = 0.0;
    app_wake_in(0.1);
    return true;
}

APP_HOOK(terminal_run_frame, HOOK_FRAME) {
    const f64 now = timer_now();
    for (PendingRun& p : s_pending) {
        if (!p.tab) continue;
        if (!p.output_at && sane::tab_has_output(p.tab)) p.output_at = now;
        const bool ready = p.output_at ? now - p.output_at >= SETTLE : now - p.opened_at >= GIVE_UP;
        if (!ready) {
            app_wake_in(0.1);
            continue;
        }
        sane::send_input(p.tab, p.input, p.len);        // false: the tab was closed or its shell ended
        drop(&p);
    }
}

APP_HOOK(terminal_run_shutdown, HOOK_SHUTDOWN) {
    for (PendingRun& p : s_pending) drop(&p);
}
