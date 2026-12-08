// Settings > General: theme, font size, closing the window, account / mode for new sessions, agent shell.
#include "agent/gitbash.h"
#include "zc/dialogs.h"
#include "app/palette.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "ce/editor_files.h"
#include "zc/str.h"
#include "imgui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool s_bash_checked, s_bash_found;
static char s_bash[1024];

void settings_reset_general() { s_bash_checked = false; }

static void changed() { state_config_changed(); }

static void on_pick_shell(void*, const char* path) {
    str_copy(g_config.shell, sizeof(g_config.shell), path);
    changed();
}

static void draw_appearance(f32 label_w, f32 w) {
    ui_separator_text("Appearance");
    ui_row_label("Theme", label_w);
    const char* preview = g_config.theme;
    for (u32 i = 0; i < theme_count(); ++i)
        if (str_ieq(theme_id(i), g_config.theme)) preview = theme_name(i);
    ImGui::SetNextItemWidth(w);
    if (ui_combo_begin("##theme", preview)) {
        for (u32 i = 0; i < theme_count(); ++i) {
            const bool sel = str_ieq(theme_id(i), g_config.theme);
            if (ui_selectable(theme_name(i), sel)) {
                str_copy(g_config.theme, sizeof(g_config.theme), theme_id(i));
                theme_set(g_config.theme);
                changed();
            }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ui_row_label("Interface zoom", label_w);
    char zl[32];
    snprintf(zl, sizeof(zl), "%d %%", (int)(g_config.ui_zoom * 100.0f + 0.5f));
    ImGui::SetNextItemWidth(w);
    if (ui_combo_begin("##ui_zoom", zl)) {
        u32 n = 0;
        const f32* steps = theme_zoom_steps(&n);
        for (u32 i = 0; i < n; ++i) {
            char item[32];
            snprintf(item, sizeof(item), steps[i] == CONFIG_UI_ZOOM_DEFAULT ? "%d %% (default)" : "%d %%", (int)(steps[i] * 100.0f + 0.5f));
            const bool sel = fabsf(steps[i] - g_config.ui_zoom) < 0.001f;
            if (ui_selectable(item, sel)) {
                g_config.ui_zoom = steps[i];
                changed();
            }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ui_row_indent(label_w);
    ui_hint("Scales the whole interface. Ctrl+= / Ctrl+- zoom in / out, Ctrl+0 resets.");

    ui_row_label("Font size", label_w);
    // The slider edits a copy while it is held and applies it on release: re-rasterizing the fonts on every drag step
    // re-lays out the whole window under the mouse.
    static f32 s_font_edit = 0.0f;
    static bool s_font_held = false;
    if (!s_font_held) s_font_edit = g_config.font_size;
    const f32 reset_w = ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(w - reset_w);
    if (ImGui::SliderFloat("##font_size", &s_font_edit, 10.0f, 24.0f, "%.1f px", ImGuiSliderFlags_AlwaysClamp))
        s_font_edit = floorf(s_font_edit * 2.0f + 0.5f) * 0.5f;
    s_font_held = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit() && s_font_edit != g_config.font_size) {
        g_config.font_size = s_font_edit;
        changed();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(g_config.font_size == CONFIG_FONT_SIZE_DEFAULT);
    if (ImGui::Button("Reset##font")) {
        g_config.font_size = CONFIG_FONT_SIZE_DEFAULT;
        changed();
    }
    ImGui::EndDisabled();
}

static void draw_window(f32 label_w) {
    ui_separator_text("Window");
    ui_row_indent(label_w);
    if (ui_checkbox("Close to tray", &g_config.close_to_tray)) changed();
    ui_row_indent(label_w);
    ui_hint(g_config.close_to_tray
                ? "The window's close button hides Overseer in the notification area; agents keep running. Click the "
                  "icon to bring it back, right-click it to quit."
                : "The window's close button quits Overseer. While agents are running it asks first: quitting stops them.");
}

static void draw_editor(f32 label_w, f32 w) {
    ui_separator_text("Built-in editor");
    ui_row_indent(label_w);
    if (ui_checkbox("Vim keybindings", &g_config.editor_vim)) changed();
    ui_row_indent(label_w);
    ui_hint("Modal Vim editing (Normal, Insert, Visual, and :w/:q commands) in the pop-out text and Markdown editor.");

    static const char* const MD_MODES[] = { "Raw", "Preview", "Side by side" };
    const u8 cur = g_config.editor_md_mode < 3 ? g_config.editor_md_mode : (u8)ED_MD_SPLIT;
    const char* md_label = "Default Markdown view";
    const f32 md_col = fmaxf(label_w, ImGui::GetCursorPosX() + ImGui::CalcTextSize(md_label).x + ImGui::GetStyle().ItemSpacing.x);
    ui_row_label(md_label, md_col);
    ImGui::SetNextItemWidth(fmaxf(ImGui::GetFontSize() * 8.0f, w - (md_col - label_w)));
    if (ui_combo_begin("##editor_md_mode", MD_MODES[cur])) {
        for (u8 i = 0; i < 3; ++i) {
            const bool sel = (cur == i);
            if (ui_selectable(MD_MODES[i], sel)) {
                g_config.editor_md_mode = i;
                changed();
            }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ui_row_indent(label_w);
    if (ui_checkbox("Word wrap", &g_config.editor_word_wrap)) changed();
}

static void draw_defaults(f32 label_w, f32 w) {
    ui_separator_text("New sessions");
    ui_row_label("Account", label_w);
    if (ui_account_combo("##def_account", &g_config.default_account, "None", w)) changed();
    ui_row_label("Permission mode", label_w);
    if (ui_mode_combo("##def_mode", g_config.default_mode, sizeof(g_config.default_mode), nullptr, w)) changed();
    ui_row_indent(label_w);
    ui_hint("A project's defaults come first, then these. Models and efforts per provider: Settings \xE2\x86\x92 Models.");
    ui_row_indent(label_w);
    if (ui_checkbox("Name chats with AI", &g_config.ai_titles)) changed();
    ui_row_indent(label_w);
    ui_hint("A fast model on the chat's account (Haiku, GPT mini, Flash-Lite; Claude Code: Haiku; Codex: GPT mini; "
            "Antigravity: Hydrogen) names it from the first prompt. Off: the prompt's first line is the name.");
    ui_row_indent(label_w);
    if (ui_checkbox("Watch CI of pull requests agents open", &g_config.watch_pr_ci)) changed();
    ui_row_indent(label_w);
    ui_hint("Needs the GitHub CLI (gh), signed in. When the checks finish, the agent is told: it asks whether to merge "
            "when they passed, or whether to fix them when they failed. A card above the composer lets you have "
            "failures fixed without being asked.");
}

static void draw_shell(f32 label_w, f32 w) {
    ui_separator_text("Agent shell");
    if (!s_bash_checked) {
        s_bash_checked = true;
        s_bash_found = gitbash_find(s_bash, sizeof(s_bash));
    }
    ui_row_label("Git Bash", label_w);
    if (s_bash_found) {
        ImGui::TextUnformatted(s_bash);
    } else {
        ImGui::TextColored(ui_col_warn(), "Not found");
        ImGui::SameLine();
        ImGui::TextLinkOpenURL("Get Git for Windows", "https://git-scm.com/downloads/win");
    }
    ui_row_label("Override", label_w);
    const f32 sp = ImGui::GetStyle().ItemSpacing.x;
    const f32 btns = ImGui::CalcTextSize("Browse…").x + ImGui::CalcTextSize("Clear").x + ImGui::GetStyle().FramePadding.x * 4.0f + sp * 2.0f;
    ImGui::SetNextItemWidth(fminf(w, ImGui::GetContentRegionAvail().x - btns));
    if (ImGui::InputTextWithHint("##shell", s_bash_found ? "use the detected Git Bash" : "path to bash.exe", g_config.shell, sizeof(g_config.shell)))
        changed();
    ImGui::SameLine();
    ImGui::BeginDisabled(folder_pick_busy());
    if (ImGui::Button("Browse…##shell")) folder_pick("Agent shell (bash.exe)", nullptr, on_pick_shell, nullptr, PICK_EXE);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!g_config.shell[0]);
    if (ImGui::Button("Clear##shell")) {
        g_config.shell[0] = 0;
        changed();
    }
    ImGui::EndDisabled();
    ui_row_indent(label_w);
    if (g_config.shell[0] && !path_is_file(g_config.shell)) ui_colored_wrapped(ui_col_error(), "File not found.");
    else if (!g_config.shell[0] && !s_bash_found) ui_colored_wrapped(ui_col_warn(), "Without Git Bash, commands run in cmd.exe.");
    else ui_hint("The agent's shell tool runs commands here (POSIX syntax).");
}

void settings_draw_general() {
    const f32 label_w = settings_label_w();
    const f32 w = ui_field_w(label_w, 20.0f);
    draw_appearance(label_w, w);
    draw_window(label_w);
    draw_editor(label_w, w);
    draw_defaults(label_w, w);
    draw_shell(label_w, w);
}

static const PaletteSetting PALETTE_ROWS[] = {
    { "Appearance", "Theme", "color dark light mode follow windows" },
    { "Appearance", "Interface zoom", "scale size dpi bigger smaller" },
    { "Appearance", "Font size", "text bigger smaller" },
    { "Window", "Close to tray", "notification area minimize background hide" },
    { "Built-in editor", "Vim keybindings", "modal editing" },
    { "Built-in editor", "Default Markdown view", "preview raw side by side split" },
    { "Built-in editor", "Word wrap", "lines editor" },
    { "New sessions", "Default account", "new sessions", "Account" },
    { "New sessions", "Default permission mode", "new sessions plan ask auto-edit full", "Permission mode" },
    { "New sessions", "Name chats with AI", "titles naming" },
    { "New sessions", "Watch CI of pull requests agents open", "github gh checks" },
    { "Agent shell", "Git Bash", "bash shell" },
    { "Agent shell", "Agent shell override", "bash.exe path", "Override" },
};

PALETTE_SOURCE(settings_general_palette) { palette_add_settings(out, SET_GENERAL, PALETTE_ROWS, ARRAY_COUNT(PALETTE_ROWS)); }
