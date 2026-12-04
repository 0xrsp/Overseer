// Terminal panel: tab strip (+ new-shell menu), the active tab's terminal view, and the public terminal_open API.
#include "app/terminal.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/terminal_internal.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "imgui.h"
#include <stdio.h>
#include <string.h>

constexpr const char* PANEL_TITLE = "Terminal";

static ShellList s_shells;
static bool s_shells_built;
static u32 s_select_id;         // tab to select in the tab bar (programmatic activation), 0 = none
static bool s_keys_focus;
static i32 s_keys_frame = -1;

const ShellList* terminal_shells() {
    if (!s_shells_built) {
        s_shells_built = true;
        shells_build(&s_shells, g_config.shell);
    }
    return &s_shells;
}

void terminal_default_dir(char* out, u32 cap) {
    // The active session's root: the project's main folder, or a chat's scratch folder (if it exists yet).
    static char root[PATH_CAP];
    const char* r = nullptr;
    if (g_sessions.active >= 0 && (u32)g_sessions.active < g_sessions.count) {
        const OpenSession* o = &g_sessions.open[g_sessions.active];
        if (state_session_root(o->project, o->id, false, root, sizeof(root))) r = root;
    }
    shell_start_dir(r, out, cap);
}

void terminal_keys_set_focus(bool focused) {
    s_keys_focus = focused;
    s_keys_frame = ImGui::GetFrameCount();
}

bool terminal_keys_focused() {
    return s_keys_focus && ImGui::GetCurrentContext() && s_keys_frame == ImGui::GetFrameCount() && term_tabs_active();
}

static void show_tab(TermTab* t) {
    if (!t) return;
    term_tabs_activate(t);
    s_select_id = t->id;
    panel_focus(PANEL_TITLE);
}

// ---- public API ------------------------------------------------------------------------------------------

bool terminal_open(const TermOpen* o) {
    if (!o) return false;
    static char cmdline[4096], env[4096], cwd[1024];
    const ShellProfile* shell = nullptr;
    const char* program = "";
    if (o->cmdline && o->cmdline[0]) {
        if (str_copy(cmdline, sizeof(cmdline), o->cmdline) != strlen(o->cmdline)) return false;
    } else {
        shell = shells_default(terminal_shells());
        if (!shell) return false;
        program = shell->name;
    }
    shell_start_dir(o->cwd, cwd, sizeof(cwd));
    if (shell && !shell_command(shell, cwd, cmdline, sizeof(cmdline))) return false;
    if (!shell_env_merge(shell ? shell->env : nullptr, o->env, o->env_count, env, sizeof(env))) return false;
    char exe[64] = "";
    if (!shell) {   // fallback title: the program's file name without extension
        const char* s = cmdline;
        const char end = *s == '"' ? '"' : ' ';
        if (*s == '"') ++s;
        const char* e = s;
        while (*e && *e != end) ++e;
        const char* base = e;
        while (base > s && base[-1] != '\\' && base[-1] != '/') --base;
        u32 n = (u32)(e - base);
        for (u32 i = n; i > 0; --i)
            if (base[i - 1] == '.') {
                n = i - 1;
                break;
            }
        if (n >= sizeof(exe)) n = sizeof(exe) - 1;
        memcpy(exe, base, n);
        exe[n] = 0;
        program = exe;
    }
    TermTabSpec spec = { o->title, program, cmdline, cwd, env, o->close_on_exit };
    TermTab* t = term_tabs_open(&spec);
    if (!t) return false;
    show_tab(t);
    return true;
}

bool terminal_open_profile(const ShellProfile* shell, const char* dir) {
    if (!shell) return false;
    char cwd[1024], cmdline[4096];
    if (dir && dir[0]) shell_start_dir(dir, cwd, sizeof(cwd));
    else terminal_default_dir(cwd, sizeof(cwd));
    if (!shell_command(shell, cwd, cmdline, sizeof(cmdline))) return false;
    TermTabSpec spec = { nullptr, shell->name, cmdline, cwd, shell->env, false };
    TermTab* t = term_tabs_open(&spec);
    if (!t) return false;
    show_tab(t);
    return true;
}

bool terminal_open_shell(const char* dir) {
    char cwd[1024];
    shell_start_dir(dir, cwd, sizeof(cwd));
    return terminal_open_profile(shells_default(terminal_shells()), cwd);
}

// ---- panel -----------------------------------------------------------------------------------------------

static void folder_name(const char* path, char* out, u32 cap) {
    const char* base = path;
    for (const char* p = path; *p; ++p)
        if ((*p == '\\' || *p == '/') && p[1]) base = p + 1;
    str_copy(out, cap, base);
    const u32 n = (u32)strlen(out);
    if (n && (out[n - 1] == '\\' || out[n - 1] == '/')) out[n - 1] = 0;
}

static void shell_items(const char* dir) {
    const ShellList* l = terminal_shells();
    for (u32 i = 0; i < l->count; ++i)
        if (ImGui::MenuItem(l->items[i].name)) terminal_open_profile(&l->items[i], dir);
}

static void new_shell_menu() {
    char dir[1024], home[1024], name[256], label[300];
    terminal_default_dir(dir, sizeof(dir));
    shell_start_dir(nullptr, home, sizeof(home));
    folder_name(dir, name, sizeof(name));
    snprintf(label, sizeof(label), "In %s", name[0] ? name : "home folder");
    ImGui::TextDisabled("%s", label);
    shell_items(dir);
    if (strcmp(dir, home) != 0 && home[0]) {
        ImGui::Separator();
        if (ImGui::BeginMenu("In home folder")) {
            shell_items(home);
            ImGui::EndMenu();
        }
    }
    if (!terminal_shells()->count) ImGui::TextDisabled("No shell found");
}

static void draw_empty() {
    ImGui::Spacing();
    ImGui::TextDisabled("No terminal open.");
    const ShellList* l = terminal_shells();
    for (u32 i = 0; i < l->count; ++i) {
        if (i) ImGui::SameLine();
        char label[96];
        snprintf(label, sizeof(label), ICON_TERMINAL "  %s", l->items[i].name);
        if (ui_button(label)) terminal_open_profile(&l->items[i], nullptr);
    }
}

static TermTab* draw_tab_strip() {
    TermTab* close = nullptr;
    TermTab* restart = nullptr;
    const ImGuiTabBarFlags bar_flags = ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_NoTooltip;
    if (ImGui::BeginTabBar("##terminal_tabs", bar_flags)) {
        for (u32 i = 0; i < term_tabs_count(); ++i) {
            TermTab* t = term_tabs_at(i);
            char title[128], label[160];
            term_tab_title(t, title, sizeof(title));
            const u32 st = t->state.load();
            snprintf(label, sizeof(label), "%s%s###term%u", title, st == TTS_EXITED || st == TTS_FAILED ? " (ended)" : "", t->id);
            bool open = true;
            const ImGuiTabItemFlags f = s_select_id == t->id ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(label, &open, f)) {
                if (!s_select_id || s_select_id == t->id) {
                    term_tabs_activate(t);
                    s_select_id = 0;
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Restart")) restart = t;
                if (ImGui::MenuItem("Close")) close = t;
                ImGui::EndPopup();
            }
            if (!open) close = t;
        }
        if (ImGui::TabItemButton(ICON_ADD, ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) ImGui::OpenPopup("##new_terminal");
        theme_help("New terminal");
        if (ImGui::BeginPopup("##new_terminal")) {
            new_shell_menu();
            ImGui::EndPopup();
        }
        ImGui::EndTabBar();
    }
    if (restart) term_tabs_restart(restart);
    if (close) term_tabs_close(close);
    return term_tabs_active();
}

PANEL(draw_terminal_panel, "Terminal", DOCK_RIGHT) {      // a tab of the side panel (app/shell.h)
    terminal_dev_panel();
    if (!term_tabs_count()) {
        terminal_keys_set_focus(false);
        draw_empty();
        return;
    }
    TermTab* t = draw_tab_strip();
    const bool focused = t && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
                         !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    terminal_keys_set_focus(focused);
    if (!t) return;
    if (focused) {      // app hotkeys left to ImGui by the key routing
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyCtrl && io.KeyShift && !io.KeyAlt) {
            if (ImGui::IsKeyPressed(ImGuiKey_C, false)) term_view_copy(t);
            if (ImGui::IsKeyPressed(ImGuiKey_V, false)) term_view_paste(t);
        }
    }
    term_view_draw(t, focused);
}

APP_HOOK(terminal_frame, HOOK_FRAME) {
    term_tabs_poll();
    terminal_dev_frame();
}

APP_HOOK(terminal_shutdown, HOOK_SHUTDOWN) { term_tabs_close_all(); }
