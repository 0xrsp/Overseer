// "Bundled tools and agents" window (Help menu): bundled programs with their versions, Git for Windows, the harness
// CLIs and the on-demand runtimes, with install hints for what is missing.
#include "app/panel.h"
#include "app/theme.h"
#include "app/tool_status.h"
#include "app/ui_widgets.h"
#include "imgui.h"
#include <math.h>
#include <stdio.h>

static bool s_open, s_focus_next;
static char s_msg[256];
static bool s_msg_err;

void tool_status_open() {
    s_open = true;
    s_focus_next = true;
    s_msg[0] = 0;
    tool_status_refresh();
}

static const char* const GROUP_TITLES[TG_COUNT] = { "Bundled with the app", "Agent shell", "Harness agents",
                                                     "Runtimes (installed on demand)" };
static const char* const GROUP_HINTS[TG_COUNT] = {
    "Shipped in the app's bin folder and put first on the agent shell's PATH (python also as python3).",
    nullptr,
    "Optional: only needed for plan / subscription accounts of that vendor. Run unmodified with their own login.",
    "Optional: only needed for MCP servers packaged for npm (npx) or Python (uvx).",
};

void tool_draw_state(const ToolInfo* t) {
    if (t->state == TS_UNCHECKED) ImGui::TextDisabled("checking…");
    else if (t->state == TS_BUNDLED) ImGui::TextColored(ui_col_ok(), "bundled");
    else if (t->state == TS_FOUND) ImGui::TextColored(ui_col_ok(), "installed");
    else ImGui::TextColored(t->group == TG_BUNDLED || t->group == TG_GIT ? ui_col_warn() : ui_col_dim(), "not found");
}

static void draw_install_hints(const ToolInfo* t) {
    ImGui::TextLinkOpenURL(t->group == TG_BUNDLED ? "Homepage" : "Install instructions", t->url);
    if (!t->install) return;
    ImGui::SameLine();
    ImGui::TextDisabled("or");
    ImGui::SameLine();
    ImGui::PushFont(g_fonts.mono, 0.0f);
    ImGui::TextUnformatted(t->install);
    ImGui::PopFont();
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy")) {
        ImGui::SetClipboardText(t->install);
        snprintf(s_msg, sizeof(s_msg), "Copied: %s", t->install);
        s_msg_err = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Run in a console")) {
        char title[96];
        snprintf(title, sizeof(title), "Install %s", t->title);
        s_msg_err = !tool_run_in_console(t->install, title, s_msg, sizeof(s_msg));
        if (!s_msg_err) snprintf(s_msg, sizeof(s_msg), "Opened a console running \"%s\". Click Check again when it is done.", t->install);
    }
}

static void draw_row(const ToolInfo* t) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::PushID(t->name);
    ImGui::PushFont(g_fonts.bold, 0.0f);
    ImGui::TextUnformatted(t->title);
    ImGui::PopFont();
    tool_draw_state(t);
    ImGui::TableNextColumn();
    ImGui::PushTextWrapPos(0.0f);
    if (t->state == TS_BUNDLED || t->state == TS_FOUND) {
        if (t->version[0]) ImGui::TextUnformatted(t->version);
        else ImGui::TextDisabled(t->version_pending ? "asking for its version…" : "(version unknown)");
    }
    ImGui::PopTextWrapPos();
    ui_hint(t->what);
    if (t->path[0] && t->state != TS_MISSING) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui_col_dim());
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(t->path);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    if (t->state == TS_MISSING) {
        if (t->group == TG_BUNDLED) ui_hint("Not in this build (configured with BUNDLE_TOOLS=OFF or the download failed).");
        draw_install_hints(t);
    }
    ImGui::PopID();
}

static void draw_window() {
    const f32 fs = ImGui::GetFontSize();
    const f32 name_w = floorf(fs * 9.0f);
    ImGui::BeginDisabled(tool_status_busy());
    if (ImGui::Button("Check again")) tool_status_refresh();
    ImGui::EndDisabled();
    if (s_msg[0]) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(s_msg_err ? ui_col_error() : ui_col_dim(), "%s", s_msg);
    }
    if (!ImGui::BeginChild("##tools_rows", ImVec2(0, 0))) {
        ImGui::EndChild();
        return;
    }
    for (u8 g = 0; g < TG_COUNT; ++g) {
        ImGui::SeparatorText(GROUP_TITLES[g]);
        if (GROUP_HINTS[g]) ui_hint(GROUP_HINTS[g]);
        char id[16];
        snprintf(id, sizeof(id), "##tg%u", g);
        if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) continue;
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed, name_w);
        ImGui::TableSetupColumn("info", ImGuiTableColumnFlags_WidthStretch);
        for (u32 i = 0; i < tool_status_count(); ++i) {
            ToolInfo t;
            tool_status_get(i, &t);
            if (t.group == g) draw_row(&t);
        }
        ImGui::EndTable();
        ImGui::Spacing();
    }
    ImGui::EndChild();
}

APP_HOOK(tool_status_frame, HOOK_FRAME) {
    if (!s_open) return;
    ui_next_window_size(48.0f, 40.0f);
    if (s_focus_next) {
        ImGui::SetNextWindowFocus();
        s_focus_next = false;
    }
    if (ui_begin_dialog("Bundled tools and agents###tool_status", &s_open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
            ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            s_open = false;
        draw_window();
    }
    ImGui::End();
}
