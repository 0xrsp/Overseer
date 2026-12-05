// Project settings window (project_settings_open): name, folders, defaults for new sessions, saved instructions,
// instruction files, the committed .ade/ folder, where sessions are stored.
#include "app/app.h"
#include "zc/dialogs.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "imgui.h"
#include "project/paths.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool s_open, s_focus_next, s_popup_was_open;
static char s_id[PROJECT_ID_LEN];
static char s_pick_id[PROJECT_ID_LEN];      // project the running folder picker adds to
static char s_sessions_dir[PATH_CAP];
static bool s_root_ok[PROJECT_ROOTS_MAX];
static char s_status[256];

static void changed() { state_projects_changed(); }

static void check_roots(const Project* p) {
    for (u32 i = 0; i < PROJECT_ROOTS_MAX; ++i) s_root_ok[i] = i < p->root_count && path_is_dir(p->roots[i]);
}

void project_settings_open(const char* project_id) {
    Project* p = project_id ? projects_find(&g_projects, project_id) : nullptr;
    if (!p) return;
    str_copy(s_id, sizeof(s_id), project_id);
    s_open = true;
    s_focus_next = true;
    s_status[0] = 0;
    if (!paths_sessions_dir(p->id, s_sessions_dir, sizeof(s_sessions_dir))) s_sessions_dir[0] = 0;
    check_roots(p);
}

static void on_pick_root(void*, const char* path) {
    Project* p = projects_find(&g_projects, s_pick_id);
    if (!p) return;
    const u32 before = p->root_count;
    if (!project_add_root(p, path)) str_copy(s_status, sizeof(s_status), p->root_count >= PROJECT_ROOTS_MAX ? "The project has the most folders it can have." : "Couldn't add that folder.");
    else if (p->root_count == before) str_copy(s_status, sizeof(s_status), "That folder is already in the project.");
    else s_status[0] = 0;
    check_roots(p);
    changed();
}

static void draw_roots(Project* p, f32 label_w) {
    const f32 btn_w = ImGui::GetFrameHeight();
    i32 remove_at = -1;
    if (ImGui::BeginTable("##roots", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        const f32 open_w = ImGui::CalcTextSize("Open").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::TableSetupColumn("Folder", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##open", ImGuiTableColumnFlags_WidthFixed, open_w);
        ImGui::TableSetupColumn("##rm", ImGuiTableColumnFlags_WidthFixed, btn_w);
        for (u32 i = 0; i < p->root_count; ++i) {
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (!s_root_ok[i]) {
                ImGui::TextColored(ui_col_error(), "!");
                ui_item_tooltip("Folder not found");
                ImGui::SameLine();
            }
            ImGui::TextUnformatted(p->roots[i]);
            if (i == 0) {
                ImGui::SameLine();
                ImGui::TextDisabled("main");
                theme_help("The main folder: the agent starts here and instruction files are read from it.");
            }
            ImGui::TableNextColumn();
            if (ImGui::Button("Open")) ui_open_folder(p->roots[i]);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(p->root_count <= 1);
            if (ImGui::Button("×", ImVec2(btn_w, 0.0f))) remove_at = (i32)i;
            ImGui::EndDisabled();
            ui_item_tooltip(p->root_count <= 1 ? "A project needs at least one folder." : "Remove from the project (the folder stays on disk)");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove_at >= 0) {
        memmove(p->roots[remove_at], p->roots[remove_at + 1], (p->root_count - (u32)remove_at - 1) * sizeof(p->roots[0]));
        --p->root_count;
        p->roots[p->root_count][0] = 0;
        check_roots(p);
        changed();
    }
    ImGui::BeginDisabled(p->root_count >= PROJECT_ROOTS_MAX || folder_pick_busy());
    if (ImGui::Button("Add folder…")) {
        str_copy(s_pick_id, sizeof(s_pick_id), p->id);
        folder_pick("Add a folder to the project", p->roots[0], on_pick_root, nullptr);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (s_status[0]) ImGui::TextColored(ui_col_warn(), "%s", s_status);
    else ImGui::TextDisabled("The agent may read and edit files in every folder listed here.");
    (void)label_w;
}

static void draw_defaults(Project* p, f32 label_w, f32 w) {
    ImGui::SeparatorText("Defaults for new sessions");
    ui_row_label("Account", label_w);
    if (ui_account_combo("##account", &p->default_account, "Global default", w)) changed();
    const u32 acct = p->default_account ? p->default_account : g_config.default_account;
    // Without a choice the project follows the account (its own, else Settings → Models), shown by name.
    char inh_model[96];
    u8 inh_effort;
    state_account_defaults(acct_find((const AcctTable*)&g_accounts, acct), inh_model, sizeof(inh_model), &inh_effort);
    ui_row_label("Model", label_w);
    if (ui_model_combo("##model", acct, p->default_model, sizeof(p->default_model), "Follow the account", inh_model, w)) changed();
    ui_row_label("Effort", label_w);
    const char* model = p->default_model[0] ? p->default_model : inh_model;
    if (ui_effort_combo("##effort", acct, model, &p->default_effort, "Follow the account", inh_effort, w)) changed();
    ui_row_label("Permission mode", label_w);
    if (ui_mode_combo("##mode", p->default_mode, sizeof(p->default_mode), "Global default", w)) changed();
}

static void file_toggle(Project* p, const char* name, u32 flag, bool global_on) {
    bool on = !(p->flags & flag);
    ImGui::BeginDisabled(!global_on);
    if (ui_checkbox(name, &on)) {
        p->flags = on ? p->flags & ~flag : p->flags | flag;
        changed();
    }
    ImGui::EndDisabled();
    if (!global_on) ui_item_tooltip("Turned off for every project in Settings > Instructions.");
}

static void draw_instructions(Project* p, f32 label_w) {
    const f32 fs = ImGui::GetFontSize();
    ImGui::SeparatorText("Instructions");
    ui_hint("Given to every session of this project, after your global instructions.");
    const ImVec2 size(-FLT_MIN, ImGui::GetTextLineHeight() * 8.0f + ImGui::GetStyle().FramePadding.y * 2.0f);
    if (ImGui::InputTextMultiline("##instructions", p->instructions, sizeof(p->instructions), size, ImGuiInputTextFlags_WordWrap))
        changed();
    const u32 used = (u32)strlen(p->instructions);
    if (used + 64 > sizeof(p->instructions)) {
        char msg[96];
        snprintf(msg, sizeof(msg), "%u of %u bytes used: longer instructions belong in a file.", used, (u32)sizeof(p->instructions) - 1);
        ui_colored_wrapped(ui_col_warn(), msg);
    }
    ui_row_label("From a file", label_w);
    ImGui::SetNextItemWidth(ui_field_w(label_w, 20.0f));
    if (ImGui::InputTextWithHint("##instr_file", "e.g. docs/agent-notes.md", p->instructions_file, sizeof(p->instructions_file))) changed();
    ui_help_marker("Its text follows the saved instructions in every session of this project; edits reach running "
                   "sessions with their next message. Absolute, or relative to the main folder.");
    ui_row_label("Instruction files", label_w);
    file_toggle(p, "AGENTS.md", PRJ_NO_AGENTS_MD, g_config.read_agents_md);
    ImGui::SameLine(0.0f, fs);
    file_toggle(p, "CLAUDE.md", PRJ_NO_CLAUDE_MD, g_config.read_claude_md);
    ImGui::SameLine(0.0f, fs);
    file_toggle(p, "GEMINI.md", PRJ_NO_GEMINI_MD, g_config.read_gemini_md);
    ui_row_label("Worktrees", label_w);
    file_toggle(p, "Code changes in a worktree", PRJ_NO_WORKTREES, g_config.worktrees);
    ui_help_marker("Agents create .overseer/worktrees/<name> on a new branch cut from dev (else main / master) and work "
                   "there instead of in this folder's checkout. Only for git repositories.");
}

static void draw_project(Project* p) {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = floorf(fs * 9.0f);
    ui_row_label("Name", label_w);
    ImGui::SetNextItemWidth(ui_field_w(label_w, 20.0f));
    if (ImGui::InputTextWithHint("##name", "Project name", p->name, sizeof(p->name))) changed();

    ImGui::SeparatorText("Folders");
    draw_roots(p, label_w);
    draw_defaults(p, label_w, ui_field_w(label_w, 20.0f));
    draw_instructions(p, label_w);

    ImGui::SeparatorText("Shared settings");
    bool ade = p->flags & PRJ_ADE_DIR;
    if (ui_checkbox("Use the project's committed .ade/ folder", &ade)) {
        p->flags = ade ? p->flags | PRJ_ADE_DIR : p->flags & ~PRJ_ADE_DIR;
        changed();
    }
    ImGui::Indent(ImGui::GetFrameHeightWithSpacing());
    ui_hint("Instructions, permission rules, MCP servers and skills in <main folder>\\.ade\\ (shared with your team through "
            "git) take precedence over the settings here.");
    ImGui::Unindent(ImGui::GetFrameHeightWithSpacing());

    ImGui::SeparatorText("Storage");
    ui_row_label("Sessions folder", label_w);
    ImGui::TextUnformatted(s_sessions_dir[0] ? s_sessions_dir : "(unavailable)");
    if (s_sessions_dir[0]) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Open")) ui_open_folder(s_sessions_dir);
    }
    ui_row_label("Project id", label_w);
    ImGui::TextDisabled("%s", p->id);
}

APP_HOOK(project_settings_frame, HOOK_FRAME) {
    if (!s_open) return;
    Project* p = projects_find(&g_projects, s_id);
    if (!p) {
        s_open = false;
        return;
    }
    ui_next_window_size(54.0f, 46.0f);
    if (s_focus_next) {
        ImGui::SetNextWindowFocus();
        s_focus_next = false;
    }
    char title[200];
    snprintf(title, sizeof(title), "Project settings: %s###project_settings", p->name[0] ? p->name : p->roots[0]);
    if (ui_begin_dialog(title, &s_open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (focused && !ImGui::GetIO().WantTextInput && !s_popup_was_open && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) s_open = false;
        ImGui::PushID(p->id);
        draw_project(p);
        ImGui::PopID();
        s_popup_was_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    } else {
        s_popup_was_open = false;
    }
    ImGui::End();
}
