// Settings > About: version and where things are stored.
#include "acct/accounts.h"
#include "app/palette.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "app/update.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "imgui.h"
#include "project/paths.h"
#include <math.h>
#include <stdio.h>

static void path_row(const char* label, const char* path, const char* open, f32 label_w) {
    ImGui::PushID(label);
    ui_row_label(label, label_w);
    ImGui::TextUnformatted(path[0] ? path : "(none)");
    if (open && open[0]) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Open")) ui_open_folder(open);
    }
    ImGui::PopID();
}

void settings_draw_about() {
    const f32 label_w = settings_label_w();
    ImGui::PushFont(g_fonts.bold, ImGui::GetFontSize() * 1.3f);
    ImGui::TextUnformatted("Overseer");
    ImGui::PopFont();
    if (paths_dev_build()) ImGui::TextDisabled("Version %s (development build, " __DATE__ ")", update_app_version());
    else ImGui::TextDisabled("Version %s", update_app_version());
    ui_hint("A native Windows environment for coding agents: your own API keys and the official Claude Code / Codex / "
            "Antigravity harnesses side by side. MIT licensed.");
    ImGui::Spacing();
    update_draw_inline_controls();
    if (ui_checkbox("Check for updates on startup", &g_config.check_updates)) state_config_changed();
    if (g_config.skip_update_tag[0]) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Skipped version %s", g_config.skip_update_tag);
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear##skip_update")) update_set_skip_tag(nullptr);
    }

    ui_separator_text("Storage");
    char dir[PATH_CAP];
    path_row("Settings folder", paths_config_dir(), paths_config_dir(), label_w);
    const char* ini = paths_ini_file();
    path_row("Settings file", paths_ini_none() ? "none (--ini none: nothing is saved)" : ini, nullptr, label_w);
    if (paths_portable_rejected()[0]) {
        char msg[512];
        snprintf(msg, sizeof(msg), "Ignored multi-acc-ade.ini next to the program: %s. The per-user settings folder is used instead.",
                 paths_portable_rejected());
        ui_row_indent(label_w);
        ui_colored_wrapped(ui_col_warn(), msg);
    }
    path_row("Data folder", paths_data_dir(), paths_data_dir(), label_w);
    if (path_join(dir, sizeof(dir), paths_data_dir(), "sessions")) path_row("Sessions", dir, path_is_dir(dir) ? dir : nullptr, label_w);
    ui_row_label("Secrets", label_w);
    ImGui::Text("Windows Credential Manager, targets %sacct/<id>", acct_cred_prefix());
    ImGui::Spacing();
    ui_hint("Settings, accounts and projects are plain ini files in the settings folder (never secrets). Sessions, "
            "checkpoints, harness config folders and usage counters live in the data folder.");
}

static const PaletteSetting PALETTE_ROWS[] = {
    { nullptr, "Check for updates on startup", "automatic update version" },
    { "Storage", "Settings folder", "config ini path storage" },
    { "Storage", "Settings file", "ini path" },
    { "Storage", "Data folder", "sessions checkpoints storage path" },
    { "Storage", "Sessions folder", "transcripts history storage", "Sessions" },
    { "Storage", "Secrets", "credential manager api keys tokens" },
};

PALETTE_SOURCE(settings_about_palette) { palette_add_settings(out, SET_ABOUT, PALETTE_ROWS, ARRAY_COUNT(PALETTE_ROWS)); }
