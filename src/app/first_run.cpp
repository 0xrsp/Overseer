// "Setup" window (Help > Setup…): Git for Windows (Git Bash is the agent shell), accounts, bundled tools. Opens by
// itself at start-up while Git for Windows is missing (unless turned off). The accounts manager opens itself when
// there are no accounts (menu_main.cpp); this window links to it. Help menu items for both windows, and
// ADE_OPEN=setup | tools for scripted screenshots (ADE_DEMO_NO_GIT=1 pretends Git is missing).
#include "zc/proc.h"
#include "app/app.h"
#include "app/palette.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/tool_status.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "imgui.h"
#include "project/paths.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char GIT_DOWNLOAD_URL[] = "https://git-scm.com/download/win";
static const char GIT_WINGET[] = "winget install --id Git.Git -e --source winget";
static const char SKIP_FILE[] = "setup-skip";      // in the config folder: don't open Setup at start-up

static bool s_open, s_focus_next;
static bool s_git_found, s_winget_found;
static char s_bash[512];
static bool s_show_at_start = true;
static char s_msg[256];
static bool s_msg_err;

static void check_git() {
    s_git_found = tool_git_bash(s_bash, sizeof(s_bash));
    if (!s_git_found) s_bash[0] = 0;
    char path[512];
    s_winget_found = proc_find_exe("winget.exe", nullptr, path, sizeof(path));
}

static bool skip_file_path(char* out, u32 cap) { return paths_config_file(SKIP_FILE, out, cap); }

static bool start_up_skipped() {
    char path[1024];
    return skip_file_path(path, sizeof(path)) && path_is_file(path);
}

static void set_show_at_start(bool show) {
    s_show_at_start = show;
    if (g_args.ini_none) return;            // scripted / scratch runs never write settings
    char path[1024];
    if (!skip_file_path(path, sizeof(path))) return;
    if (show) file_delete(path);
    else file_write_atomic(path, "1\n", 2);
}

void first_run_open() {
    s_open = true;
    s_focus_next = true;
    s_msg[0] = 0;
    s_show_at_start = !start_up_skipped();
    check_git();
    tool_status_refresh();
}

bool first_run_is_open() { return s_open; }

static void draw_git() {
    const f32 label_w = floorf(ImGui::GetFontSize() * 7.0f);
    ImGui::SeparatorText("Git for Windows");
    ToolInfo git = {};
    for (u32 i = 0; i < tool_status_count(); ++i) {
        tool_status_get(i, &git);
        if (git.group == TG_GIT) break;
    }
    ui_row_label("Git Bash", label_w);
    if (s_git_found) {
        ImGui::TextColored(ui_col_ok(), "found");
        ImGui::SameLine();
        ImGui::TextUnformatted(s_bash);
        if (git.version[0]) {
            ui_row_indent(label_w);
            ImGui::TextDisabled("%s", git.version);
        }
        ui_row_indent(label_w);
        ImGui::BeginGroup();
        ui_hint("The agent's shell tool runs commands in this Git Bash.");
        ImGui::EndGroup();
        return;
    }
    ImGui::TextColored(ui_col_warn(), "not found");
    ImGui::Spacing();
    ui_colored_wrapped(ImGui::GetStyleColorVec4(ImGuiCol_Text),
                       "The agent's shell tool runs its commands in Git Bash, which comes with Git for Windows. Models write "
                       "POSIX shell commands (ls, grep, sed, pipes, &&); without Git Bash they run under cmd.exe, where most "
                       "of them fail. Claude Code needs Git Bash on Windows as well, and git itself is used for the project "
                       "status shown to the agent.");
    ImGui::Spacing();
    if (ImGui::Button("Open the download page")) ui_open_url(GIT_DOWNLOAD_URL);
    ImGui::SameLine();
    ImGui::BeginDisabled(!s_winget_found);
    if (ImGui::Button("Install with winget…")) {
        s_msg_err = !tool_run_in_console(GIT_WINGET, "Install Git for Windows", s_msg, sizeof(s_msg));
        if (!s_msg_err) str_copy(s_msg, sizeof(s_msg), "Opened a console running winget. Click Check again when it has finished.");
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Check again")) {
        check_git();
        tool_status_refresh();
        s_msg[0] = 0;
        if (s_git_found) {
            str_copy(s_msg, sizeof(s_msg), "Git for Windows found. New agent turns use Git Bash.");
            s_msg_err = false;
        }
    }
    ImGui::PushFont(g_fonts.mono, 0.0f);
    ImGui::TextDisabled("%s", GIT_WINGET);
    ImGui::PopFont();
    if (!s_winget_found) ui_hint("winget (App Installer) wasn't found: use the download page.");
    else ui_hint("winget runs in its own console window and may ask for confirmation or administrator rights.");
}

static void draw_accounts() {
    ImGui::SeparatorText("Accounts");
    const u32 n = g_accounts.rows.count;
    if (n) {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%u account%s", n, n == 1 ? "" : "s");
        ImGui::SameLine();
        if (ImGui::Button("Manage accounts…")) accounts_ui_open();
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ui_col_warn(), "No accounts yet");
        ImGui::SameLine();
        if (ImGui::Button("Add account…")) accounts_ui_open();
        ui_hint("Add an API key (Anthropic, OpenAI, Google, OpenAI-compatible) or a Claude Code / Codex / Antigravity sign-in.");
    }
}

static void draw_tools() {
    ImGui::SeparatorText("Bundled tools");
    for (u32 i = 0; i < tool_status_count(); ++i) {
        ToolInfo t;
        tool_status_get(i, &t);
        if (t.group != TG_BUNDLED) continue;
        ImGui::PushID((int)i);
        ImGui::TextUnformatted(t.name);
        ImGui::SameLine(floorf(ImGui::GetFontSize() * 5.0f));
        tool_draw_state(&t);
        if (t.version[0]) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", t.version);
        }
        ImGui::PopID();
    }
    if (ImGui::Button("Tools and agents…")) tool_status_open();
}

static void draw_window() {
    ui_hint("Overseer runs coding agents on your projects. This checks what they need on this computer.");
    draw_git();
    if (s_msg[0]) ui_colored_wrapped(s_msg_err ? ui_col_error() : ui_col_dim(), s_msg);
    draw_accounts();
    draw_tools();
    ImGui::Spacing();
    ImGui::Separator();
    bool show = s_show_at_start;
    if (ui_checkbox("Show this at start-up while Git for Windows is missing", &show)) set_show_at_start(show);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - ImGui::CalcTextSize("Close").x -
                    ImGui::GetStyle().FramePadding.x * 2.0f);
    if (ImGui::Button("Close")) s_open = false;
}

static void open_from_env() {
    char v[32];
    const DWORD n = GetEnvironmentVariableA("ADE_OPEN", v, sizeof(v));
    if (!n || n >= sizeof(v)) return;
    if (!strcmp(v, "setup")) first_run_open();
    else if (!strcmp(v, "tools")) tool_status_open();
}

APP_HOOK(first_run_frame, HOOK_FRAME) {
    static bool s_started;
    if (!s_started) {
        s_started = true;
        check_git();
        if (!g_args.scripted && !s_git_found && !start_up_skipped()) first_run_open();
        open_from_env();
    }
    if (!s_open) return;
    ui_next_window_size(40.0f, 34.0f);
    if (s_focus_next) {
        ImGui::SetNextWindowFocus();
        s_focus_next = false;
    }
    if (ui_begin_dialog("Setup###first_run", &s_open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            s_open = false;
        draw_window();
    }
    ImGui::End();
}

COMMAND(cmd_setup, "Help", "Setup\xE2\x80\xA6", nullptr, "first run wizard welcome get started git") { first_run_open(); }
COMMAND(cmd_tool_status, "Help", "Bundled tools and agents\xE2\x80\xA6", nullptr, "rg fd jq python harness status") { tool_status_open(); }

APP_HOOK(first_run_menu, HOOK_MENU) {
    // View first, so Help ends up after it in the bar (same-named menus merge: main_gui fills View later).
    if (ImGui::BeginMenu("View")) ImGui::EndMenu();
    if (!ImGui::BeginMenu("Help")) return;
    MENU_COMMAND(cmd_setup);
    MENU_COMMAND(cmd_tool_status);
    ImGui::EndMenu();
}
