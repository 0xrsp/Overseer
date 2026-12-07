// Settings > Permissions: default mode and the global rule list (validated with perm_rule_parse).
#include "agent/perm.h"
#include "app/palette.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "imgui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static char s_new_rule[CONFIG_RULE_LEN];
static char s_new_err[160];

static const char RULE_HELP[] =
    "<allow | ask | deny> <tool> [pattern]\n"
    "\n"
    "allow shell git status*     shell: wildcard over the command (* any run, ? one char)\n"
    "allow edit src/**           file tools: glob over the project-relative path\n"
    "deny write *.env\n"
    "ask web_fetch               no pattern: every call of the tool\n"
    "allow mcp__github__*        the tool name is a glob too\n"
    "\n"
    "\"edit\" covers every file-writing tool, \"read\" every read-only tool that takes a path.\n"
    "Order: deny > plan mode > ask > allow > full mode > outside the project (ask) > the mode's default.\n"
    "A compound shell command (&&, |, ;) is allowed only when every part matches an allow rule.";

static bool rule_valid(const char* line, char* err, u32 cap) {
    PermRule r;
    return perm_rule_parse(line, &r, err, cap);
}

static void add_rule() {
    s_new_err[0] = 0;
    if (!rule_valid(s_new_rule, s_new_err, sizeof(s_new_err))) return;
    for (u32 i = 0; i < g_config.rule_count; ++i)
        if (!strcmp(g_config.rules[i], s_new_rule)) {
            str_copy(s_new_err, sizeof(s_new_err), "That rule is already in the list.");
            return;
        }
    if (g_config.rule_count >= CONFIG_RULE_MAX) {
        str_copy(s_new_err, sizeof(s_new_err), "The list is full.");
        return;
    }
    str_copy(g_config.rules[g_config.rule_count++], CONFIG_RULE_LEN, s_new_rule);
    s_new_rule[0] = 0;
    state_config_changed();
}

static void draw_rules() {
    const f32 btn_w = ImGui::GetFrameHeight();
    i32 remove_at = -1;
    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp;
    if (ImGui::BeginTable("##rules", 2, flags)) {
        ImGui::TableSetupColumn("Rule", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##actions", ImGuiTableColumnFlags_WidthFixed, btn_w);
        for (u32 i = 0; i < g_config.rule_count; ++i) {
            ImGui::PushID((int)i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            char err[160];
            const bool ok = rule_valid(g_config.rules[i], err, sizeof(err));
            if (g_fonts.mono) ImGui::PushFont(g_fonts.mono, 0.0f);
            if (!ok) ImGui::PushStyleColor(ImGuiCol_Text, ui_col_error());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##rule", g_config.rules[i], CONFIG_RULE_LEN)) state_config_changed();
            if (!ok) ImGui::PopStyleColor();
            if (g_fonts.mono) ImGui::PopFont();
            if (!ok) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(ui_col_error(), "Ignored: %s", err);
                ImGui::PopTextWrapPos();
            }
            ImGui::TableNextColumn();
            if (ImGui::Button("×", ImVec2(btn_w, 0.0f))) remove_at = (i32)i;
            ui_item_tooltip("Remove");
            ImGui::PopID();
        }
        if (!g_config.rule_count) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("No rules: the permission mode decides.");
        }
        ImGui::EndTable();
    }
    if (remove_at >= 0) {
        memmove(g_config.rules[remove_at], g_config.rules[remove_at + 1], (g_config.rule_count - (u32)remove_at - 1) * CONFIG_RULE_LEN);
        --g_config.rule_count;
        g_config.rules[g_config.rule_count][0] = 0;
        state_config_changed();
    }
}

void settings_draw_permissions() {
    const f32 label_w = settings_label_w();

    ui_separator_text("Default mode");
    ui_row_label("New sessions", label_w);
    if (ui_mode_combo("##mode", g_config.default_mode, sizeof(g_config.default_mode), nullptr, ui_field_w(label_w, 20.0f))) state_config_changed();
    ui_row_indent(label_w);
    ui_hint("Plan: read-only. Ask: edits and commands ask first. Auto-edit: edits are free, commands ask. Full: everything is "
            "allowed except deny rules. Paths outside the project always ask.");

    ui_separator_text("Rules");
    ui_hint("For every project (a project can add its own). Invalid rules are shown in red and ignored.");
    ImGui::Spacing();
    draw_rules();

    ImGui::Spacing();
    const f32 add_w = ImGui::CalcTextSize("Add").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    if (g_fonts.mono) ImGui::PushFont(g_fonts.mono, 0.0f);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - add_w - ImGui::GetStyle().ItemSpacing.x);
    const bool enter = ImGui::InputTextWithHint("##new_rule", "allow shell npm test*", s_new_rule, sizeof(s_new_rule),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    if (g_fonts.mono) ImGui::PopFont();
    if (enter) ImGui::SetKeyboardFocusHere(-1);
    ImGui::SameLine();
    ImGui::BeginDisabled(!s_new_rule[0] || g_config.rule_count >= CONFIG_RULE_MAX);
    if (ImGui::Button("Add") || (enter && s_new_rule[0])) add_rule();
    ImGui::EndDisabled();
    if (s_new_err[0]) ui_colored_wrapped(ui_col_error(), s_new_err);

    ImGui::Spacing();
    if (ImGui::TreeNode("Rule format")) {
        if (g_fonts.mono) ImGui::PushFont(g_fonts.mono, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ui_col_dim());
        ImGui::TextUnformatted(RULE_HELP);
        ImGui::PopStyleColor();
        if (g_fonts.mono) ImGui::PopFont();
        ImGui::TreePop();
    }
}

static const PaletteSetting PALETTE_ROWS[] = {
    { "Default mode", "Default permission mode", "plan ask auto-edit full new sessions", "New sessions" },
    { nullptr, "Permission rules", "allow deny ask shell tools commands", "Rules" },
};

PALETTE_SOURCE(settings_perms_palette) { palette_add_settings(out, SET_PERMISSIONS, PALETTE_ROWS, ARRAY_COUNT(PALETTE_ROWS)); }
