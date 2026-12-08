// Settings > Instructions: global saved instructions (instructions.md), instruction files read by default, and the
// app preamble override (preamble.md beside it).
#include "app/palette.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/ui_widgets.h"
#include "app/worktree_clean_ui.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "imgui.h"
#include "project/paths.h"
#include "project/prompt.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 INSTRUCTIONS_MAX = 1024 * 1024;
constexpr u32 PREAMBLE_MAX = 64 * 1024;

struct FileEditor {
    UiText text;
    bool loaded, dirty;
    char status[160];
    bool status_err;
};
}  // namespace

static FileEditor s_instr, s_pre;
static UiText s_override;               // preamble.md as saved ("" = none)
static bool s_override_loaded;

// ---- preamble.md -----------------------------------------------------------------------------------------

static bool preamble_path(char* out, u32 cap) { return !paths_ini_none() && paths_config_file("preamble.md", out, cap); }

static void override_load() {
    s_override_loaded = true;
    ui_text_set(&s_override, "", 0);
    char path[PATH_CAP];
    if (!preamble_path(path, sizeof(path))) return;
    u32 len = 0;
    if (char* t = file_read_all(path, PREAMBLE_MAX, &len)) {
        ui_text_set(&s_override, t, len);
        free(t);
    }
}

const char* settings_preamble_override() {
    if (!s_override_loaded) override_load();
    return s_override.len ? s_override.data : nullptr;
}

static const char* builtin_preamble() {
    const char* p = prompt_default_preamble();
    return p ? p : "";
}

// ---- loading / saving ------------------------------------------------------------------------------------

static void instr_load() {
    u32 len = 0;
    char* t = config_instructions_load(&len);
    ui_text_set(&s_instr.text, t ? t : "", t ? (u32)strlen(t) : 0);
    free(t);
    s_instr.loaded = true;
    s_instr.dirty = false;
}

static void instr_save() {
    const bool ok = config_instructions_save(ui_text_str(&s_instr.text), s_instr.text.len);
    s_instr.dirty = !ok;
    s_instr.status_err = !ok;
    str_copy(s_instr.status, sizeof(s_instr.status),
             ok ? "Saved. Sessions already running get a short note about the change with your next message."
                : paths_ini_none() ? "Not saved: this is a scratch run (--ini none)." : "Couldn't save instructions.md.");
}

static void pre_load() {
    const char* o = settings_preamble_override();
    const char* t = o ? o : builtin_preamble();
    ui_text_set(&s_pre.text, t, (u32)strlen(t));
    s_pre.loaded = true;
    s_pre.dirty = false;
}

// Writes preamble.md, or deletes it when the text is the built-in one.
static void pre_save(bool reset) {
    if (reset) ui_text_set(&s_pre.text, builtin_preamble(), (u32)strlen(builtin_preamble()));
    char path[PATH_CAP];
    if (!preamble_path(path, sizeof(path))) {
        s_pre.status_err = true;
        str_copy(s_pre.status, sizeof(s_pre.status), "Not saved: this is a scratch run (--ini none).");
        s_pre.dirty = !reset;
        return;
    }
    const bool builtin = !strcmp(ui_text_str(&s_pre.text), builtin_preamble());
    const bool ok = builtin ? (file_delete(path) || !path_is_file(path)) : file_write_atomic(path, s_pre.text.data, s_pre.text.len);
    s_pre.status_err = !ok;
    s_pre.dirty = !ok;
    str_copy(s_pre.status, sizeof(s_pre.status), !ok ? "Couldn't save preamble.md." : builtin ? "Using the built-in preamble." : "Saved. New sessions use it.");
    if (ok) override_load();
}

void settings_reset_instructions() {
    if (!s_instr.dirty) s_instr.loaded = false;
    if (!s_pre.dirty) s_pre.loaded = false;
    s_instr.status[0] = s_pre.status[0] = 0;
}

bool settings_instructions_dirty() { return s_instr.dirty || s_pre.dirty; }

// ---- page ------------------------------------------------------------------------------------------------

// Save / Revert buttons; the caller may add more buttons with SameLine, then calls save_status.
static void save_buttons(FileEditor* e, void (*save)(), void (*revert)()) {
    ImGui::BeginDisabled(!e->dirty);
    if (ImGui::Button("Save")) save();
    ImGui::SameLine();
    if (ImGui::Button("Revert")) {
        revert();
        e->status[0] = 0;
    }
    ImGui::EndDisabled();
}

static void save_status(const FileEditor* e, const char* idle) {
    const char* text = e->dirty && !e->status_err ? "Unsaved changes" : e->status[0] ? e->status : idle;
    if (!text || !text[0]) return;
    ImGui::SameLine(0.0f, ImGui::GetFontSize());
    ImGui::AlignTextToFramePadding();
    const ImVec4 col = e->dirty && !e->status_err ? ui_col_warn() : e->status_err ? ui_col_error() : ui_col_dim();
    ImGui::TextColored(col, "%s", text);
}

static void instr_save_cb() { instr_save(); }
static void pre_save_cb() { pre_save(false); }

void settings_draw_instructions() {
    const f32 fs = ImGui::GetFontSize();
    const f32 lh = ImGui::GetTextLineHeight();
    if (!s_instr.loaded) instr_load();
    if (!s_pre.loaded) pre_load();

    ui_separator_text("Saved instructions");
    ui_hint("Given to every session in every project, after the app preamble and before the project's own instructions. "
            "Markdown is fine.");
    char path[PATH_CAP];
    if (!paths_ini_none() && paths_config_file("instructions.md", path, sizeof(path))) ImGui::TextDisabled("%s", path);
    const f32 h = fmaxf(lh * 8.0f, fminf(lh * 16.0f, ImGui::GetContentRegionAvail().y * 0.45f));
    if (ui_text_editor("##instructions", &s_instr.text, ImVec2(-FLT_MIN, h), INSTRUCTIONS_MAX, false, true)) {
        s_instr.dirty = true;
        s_instr.status[0] = 0;
        s_instr.status_err = false;
    }
    save_buttons(&s_instr, instr_save_cb, instr_load);
    save_status(&s_instr, nullptr);

    ui_separator_text("Instruction files");
    ui_hint("Read from each project's main folder and added after the saved instructions (identical files only once). "
            "A project can turn each one off.");
    if (ui_checkbox("AGENTS.md", &g_config.read_agents_md)) state_config_changed();
    ImGui::SameLine(0.0f, fs * 1.5f);
    if (ui_checkbox("CLAUDE.md", &g_config.read_claude_md)) state_config_changed();
    ImGui::SameLine(0.0f, fs * 1.5f);
    if (ui_checkbox("GEMINI.md", &g_config.read_gemini_md)) state_config_changed();

    ui_separator_text("Worktrees");
    ui_hint("In git projects agents make code changes in a worktree of their own (.overseer/worktrees/<name>, a new "
            "branch cut from dev, else main / master), not in your checkout. A project can turn this off.");
    if (ui_checkbox("Code changes in a worktree", &g_config.worktrees)) state_config_changed();
    ImGui::Spacing();
    {
        const bool busy = wt_clean_busy();
        const bool has_projects = g_projects.rows.count > 0;
        ImGui::BeginDisabled(busy || !has_projects);
        if (ImGui::Button(busy ? "Cleaning up project worktrees\xE2\x80\xA6" : "Clean up project worktrees\xE2\x80\xA6"))
            wt_clean_start_all();
        ImGui::EndDisabled();
        char status[256];
        bool is_err = false;
        if (wt_clean_status(status, sizeof(status), &is_err))
            ui_colored_wrapped(is_err ? ui_col_error() : ui_col_dim(), status);
        ui_hint("Finds linked worktrees in all added projects with no uncommitted changes, no unpushed commits and no "
                "activity for at least 24 hours, and lists them so you can pick which to delete.");
    }

    ui_separator_text("App preamble");
    ui_hint("The first part of the system prompt: where the agent runs and which tools it has. Harness agents (Claude Code, "
            "Codex, Antigravity) keep their own system prompts and only get the instructions appended.");
    const bool builtin = !strcmp(ui_text_str(&s_pre.text), builtin_preamble());
    if (!builtin_preamble()[0] && builtin) ImGui::TextColored(ui_col_warn(), "The built-in preamble isn't available in this build.");
    if (ui_text_editor("##preamble", &s_pre.text, ImVec2(-FLT_MIN, lh * 12.0f), PREAMBLE_MAX, true, true)) {
        s_pre.dirty = true;
        s_pre.status[0] = 0;
        s_pre.status_err = false;
    }
    save_buttons(&s_pre, pre_save_cb, pre_load);
    ImGui::SameLine();
    ImGui::BeginDisabled(builtin && !settings_preamble_override());
    if (ImGui::Button("Reset to built-in")) pre_save(true);
    ImGui::EndDisabled();
    save_status(&s_pre, settings_preamble_override() ? "Using your override." : "Using the built-in preamble.");
}

static const PaletteSetting PALETTE_ROWS[] = {
    { nullptr, "Saved instructions", "prompt system every project instructions.md", "Saved instructions" },
    { "Instruction files", "Read AGENTS.md", "instruction files", "AGENTS.md" },
    { "Instruction files", "Read CLAUDE.md", "instruction files", "CLAUDE.md" },
    { "Instruction files", "Read GEMINI.md", "instruction files", "GEMINI.md" },
    { "Worktrees", "Code changes in a worktree", "git branch isolation" },
    { nullptr, "App preamble", "system prompt override preamble.md" },
};

PALETTE_SOURCE(settings_instructions_palette) {
    palette_add_settings(out, SET_INSTRUCTIONS, PALETTE_ROWS, ARRAY_COUNT(PALETTE_ROWS));
}
