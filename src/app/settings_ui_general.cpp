// Settings > General: theme, font size, defaults for new sessions, agent shell.
#include "agent/gitbash.h"
#include "app/folder_pick.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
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
    ImGui::SeparatorText("Appearance");
    ui_row_label("Theme", label_w);
    const char* preview = g_config.theme;
    for (u32 i = 0; i < theme_count(); ++i)
        if (str_ieq(theme_id(i), g_config.theme)) preview = theme_name(i);
    ImGui::SetNextItemWidth(w);
    if (ui_combo_begin("##theme", preview)) {
        for (u32 i = 0; i < theme_count(); ++i) {
            const bool sel = str_ieq(theme_id(i), g_config.theme);
            if (ImGui::Selectable(theme_name(i), sel)) {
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
            if (ImGui::Selectable(item, sel)) {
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
    f32 size = g_config.font_size;
    const f32 reset_w = ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(w - reset_w);
    if (ImGui::SliderFloat("##font_size", &size, 10.0f, 24.0f, "%.1f px", ImGuiSliderFlags_AlwaysClamp)) {
        size = floorf(size * 2.0f + 0.5f) * 0.5f;
        if (size != g_config.font_size) {
            g_config.font_size = size;
            changed();
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(g_config.font_size == CONFIG_FONT_SIZE_DEFAULT);
    if (ImGui::Button("Reset##font")) {
        g_config.font_size = CONFIG_FONT_SIZE_DEFAULT;
        changed();
    }
    ImGui::EndDisabled();
}

static void draw_defaults(f32 label_w, f32 w) {
    ImGui::SeparatorText("New sessions");
    ui_row_label("Account", label_w);
    if (ui_account_combo("##def_account", &g_config.default_account, "None", w)) changed();
    const u32 acct = g_config.default_account;
    ui_row_label("Model", label_w);
    if (ui_model_combo("##def_model", acct, g_config.default_model, sizeof(g_config.default_model), "The account's default", w)) changed();
    ui_row_label("Effort", label_w);
    if (ui_effort_combo("##def_effort", acct, g_config.default_model, &g_config.default_effort, "Model default", w)) changed();
    ui_row_label("Permission mode", label_w);
    if (ui_mode_combo("##def_mode", g_config.default_mode, sizeof(g_config.default_mode), nullptr, w)) changed();
    ui_row_indent(label_w);
    ui_hint("A project's defaults come first, then the account's, then these. Each session can change them in the chat.");
}

static void draw_shell(f32 label_w, f32 w) {
    ImGui::SeparatorText("Agent shell");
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
    draw_defaults(label_w, w);
    draw_shell(label_w, w);
}
