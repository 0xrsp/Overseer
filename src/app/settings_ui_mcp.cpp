// Settings > MCP servers: the global list (data only; the MCP client reads g_config.mcp).
#include "app/icons.h"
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

static u32 s_sel;

static void changed() {
    state_config_changed();
    state_mcp_changed();
}

static bool name_taken(u32 self, const char* name) {
    for (u32 i = 0; i < g_config.mcp_count; ++i)
        if (i != self && str_ieq(g_config.mcp[i].name, name)) return true;
    return false;
}

static void add_server() {
    if (g_config.mcp_count >= CONFIG_MCP_MAX) return;
    McpServerConf* m = &g_config.mcp[g_config.mcp_count];
    memset(m, 0, sizeof(*m));
    m->enabled = true;
    for (u32 n = g_config.mcp_count + 1;; ++n) {
        snprintf(m->name, sizeof(m->name), "server-%u", n);
        if (!name_taken(g_config.mcp_count, m->name)) break;
    }
    s_sel = g_config.mcp_count++;
    changed();
}

static void remove_server(u32 i) {
    if (i >= g_config.mcp_count) return;
    memmove(&g_config.mcp[i], &g_config.mcp[i + 1], (g_config.mcp_count - i - 1) * sizeof(McpServerConf));
    --g_config.mcp_count;
    memset(&g_config.mcp[g_config.mcp_count], 0, sizeof(McpServerConf));
    if (s_sel >= g_config.mcp_count && s_sel) --s_sel;
    changed();
}

// Lines of a '\n'-separated list that lack '='.
static u32 env_bad_lines(const char* env) {
    u32 bad = 0;
    for (const char* p = env; *p;) {
        const char* e = strchr(p, '\n');
        const u32 n = e ? (u32)(e - p) : (u32)strlen(p);
        bool eq = false;
        for (u32 i = 0; i < n; ++i) eq |= p[i] == '=';
        if (n && !eq) ++bad;
        p += n + (e ? 1 : 0);
    }
    return bad;
}

static void multiline(const char* id, char* buf, u32 cap, f32 lines) {
    if (g_fonts.mono) ImGui::PushFont(g_fonts.mono, 0.0f);
    const ImVec2 size(-FLT_MIN, ImGui::GetTextLineHeight() * lines + ImGui::GetStyle().FramePadding.y * 2.0f);
    if (ImGui::InputTextMultiline(id, buf, cap, size)) changed();
    if (g_fonts.mono) ImGui::PopFont();
}

static void draw_editor(McpServerConf* m, f32 label_w) {
    const f32 fs = ImGui::GetFontSize();
    const f32 right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ui_row_label("Name", label_w);
    ImGui::SetNextItemWidth(fs * 14.0f);
    if (ImGui::InputText("##name", m->name, sizeof(m->name))) changed();
    ImGui::SameLine();
    if (ui_checkbox("Enabled", &m->enabled)) changed();
    ImGui::SameLine();
    const f32 rm_w = ImGui::CalcTextSize("Remove").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetCursorPosX(right_edge - rm_w);
    if (ui_danger_button("Remove")) {
        remove_server((u32)(m - g_config.mcp));
        return;
    }
    if (m->name[0]) {
        ui_row_indent(label_w);
        char msg[160];
        snprintf(msg, sizeof(msg), "Its tools appear as mcp__%s__<tool>.", m->name);
        ui_hint(msg);
    }

    ui_separator_text("Local server (stdio)");
    ui_row_label("Command", label_w);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##cmd", "npx, uvx, C:\\tools\\server.exe, …", m->command, sizeof(m->command))) changed();
    ui_row_label("Arguments", label_w);
    multiline("##args", m->args, sizeof(m->args), 3.0f);
    ui_row_indent(label_w);
    ui_hint("One argument per line.");
    ui_row_label("Environment", label_w);
    multiline("##env", m->env, sizeof(m->env), 3.0f);
    ui_row_indent(label_w);
    if (const u32 bad = env_bad_lines(m->env)) {
        char msg[96];
        snprintf(msg, sizeof(msg), "%u line%s without NAME=VALUE (ignored).", bad, bad == 1 ? "" : "s");
        ui_colored_wrapped(ui_col_warn(), msg);
        ui_row_indent(label_w);
    }
    ui_hint("NAME=VALUE per line. Stored in plain text in multi-acc-ade.ini: don't put tokens here yet.");

    ui_separator_text("Remote server (streamable HTTP)");
    ui_row_label("URL", label_w);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##url", "https://example.com/mcp", m->url, sizeof(m->url))) changed();

    ImGui::Spacing();
    if (!m->name[0] || (!m->command[0] && !m->url[0]))
        ui_colored_wrapped(ui_col_warn(), "Not saved until it has a name and a command or a URL.");
    else if (m->command[0] && m->url[0])
        ui_colored_wrapped(ui_col_warn(), "Both a command and a URL are set: the command is used.");
    if (name_taken((u32)(m - g_config.mcp), m->name)) ui_colored_wrapped(ui_col_warn(), "Another server has the same name.");
}

void settings_draw_mcp() {
    const f32 fs = ImGui::GetFontSize();
    ui_hint("MCP servers give the agent more tools. These are available in every project; harness agents get them too.");
    ImGui::Spacing();
    ui_separator_text("Built-in servers");
    if (ui_checkbox("Peregrine (reverse-engineering tools)", &g_config.peregrine)) state_config_changed();
    ui_hint("Off by default (adds ~700 tokens per request when enabled). Enable when reverse-engineering binaries.");
    ImGui::Spacing();
    ui_separator_text("Configured servers");
    if (s_sel >= g_config.mcp_count) s_sel = g_config.mcp_count ? g_config.mcp_count - 1 : 0;
    const f32 list_w = floorf(fs * 11.0f);
    if (ui_begin_pane("##mcp_list", ImVec2(list_w, 0.0f))) {
        const f32 btn_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
        if (ImGui::BeginChild("##mcp_rows", ImVec2(0.0f, -btn_h))) {
            for (u32 i = 0; i < g_config.mcp_count; ++i) {
                const McpServerConf* m = &g_config.mcp[i];
                ImGui::PushID((int)i);
                if (!m->enabled) ImGui::PushStyleColor(ImGuiCol_Text, ui_col_dim());
                if (ui_selectable(m->name[0] ? m->name : "(unnamed)", s_sel == i)) s_sel = i;
                if (!m->enabled) ImGui::PopStyleColor();
                ImGui::PopID();
            }
            if (!g_config.mcp_count) ImGui::TextDisabled("None yet.");
        }
        ImGui::EndChild();
        ImGui::BeginDisabled(g_config.mcp_count >= CONFIG_MCP_MAX);
        if (ImGui::Button("Add server", ImVec2(-FLT_MIN, 0.0f))) add_server();
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##mcp_edit", ImVec2(0.0f, 0.0f))) {
        if (s_sel < g_config.mcp_count) {
            ImGui::PushID((int)s_sel);
            draw_editor(&g_config.mcp[s_sel], floorf(fs * 7.0f));
            ImGui::PopID();
        } else {
            ImGui::TextDisabled("Add a server to configure it.");
        }
    }
    ImGui::EndChild();
}

void settings_mcp_select(u32 index) {
    if (index < g_config.mcp_count) s_sel = index;
}

static const PaletteSetting PALETTE_ROWS[] = {
    { "Built-in servers", "Peregrine (reverse-engineering tools)", "mcp disassembler decompiler binary" },
    { nullptr, "Configured MCP servers", "add server tools stdio http", "Configured servers" },
};

static void run_server(const PaletteItem* it) {
    for (u32 i = 0; i < g_config.mcp_count; ++i)
        if (!strcmp(g_config.mcp[i].name, it->b)) settings_mcp_select(i);
    settings_ui_open_page(SET_MCP);
}

PALETTE_SOURCE(settings_mcp_palette) {
    palette_add_settings(out, SET_MCP, PALETTE_ROWS, ARRAY_COUNT(PALETTE_ROWS));
    for (u32 i = 0; i < g_config.mcp_count; ++i) {
        const McpServerConf* m = &g_config.mcp[i];
        if (!m->name[0]) continue;
        char label[128];
        snprintf(label, sizeof(label), "MCP server: %s", m->name);
        PaletteItem* it = palette_add(out, PAL_SETTING, label, run_server);
        if (!it) return;
        str_copy(it->detail, sizeof(it->detail), m->enabled ? "Settings \xE2\x80\xBA MCP servers" : "Settings \xE2\x80\xBA MCP servers (off)");
        str_copy(it->b, sizeof(it->b), m->name);
        it->icon = ICON_PUZZLE;
    }
}
