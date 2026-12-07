// View > Scratchpad: a floating plain-text notepad. The text autosaves to scratchpad.txt in the config folder (beside
// multi-acc-ade.ini) a moment after the last edit, when the window closes and at exit. --ini none: kept in memory only.
#include "app/app.h"
#include "app/panel.h"
#include "app/scratchpad.h"
#include "app/ui_widgets.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "imgui.h"
#include "project/paths.h"
#include <float.h>
#include <stdlib.h>

namespace {
constexpr u32 SCRATCH_MAX = 4u * 1024 * 1024;
constexpr f64 SAVE_DELAY = 1.0;        // seconds after the last keystroke
}  // namespace

static UiText s_text;
static bool s_loaded, s_dirty, s_read_only, s_save_failed;
static f64 s_edit_at;
static char s_path[PATH_CAP];
static u64 s_drawn_frame;
static bool s_focused, s_focus_req;     // the window had the focus last frame / take it next frame

static bool scratch_path(char* out, u32 cap) { return !paths_ini_none() && paths_config_file("scratchpad.txt", out, cap); }

static void scratch_load() {
    s_loaded = true;
    ui_text_set(&s_text, "", 0);
    if (!scratch_path(s_path, sizeof(s_path))) {
        s_path[0] = 0;
        return;
    }
    FileLoad fl = {};
    const u8 st = file_load_or_set_aside(s_path, SCRATCH_MAX, file_check_text, nullptr, &fl);
    if (st == FILE_LOAD_OK) {
        u32 n = 0;      // CRLF -> LF: ImGui keeps a '\r' as an invisible character the cursor stops on
        for (u32 i = 0; i < fl.len; ++i)
            if (fl.data[i] != '\r') fl.data[n++] = fl.data[i];
        ui_text_set(&s_text, fl.data, n);
    }
    // A folder in the way or a file we couldn't read nor move aside: never overwrite it.
    s_read_only = st == FILE_LOAD_NOT_FILE || st == FILE_LOAD_STUCK;
    free(fl.data);
}

static void scratch_save() {
    if (!s_dirty) return;
    if (!s_path[0] || s_read_only) {
        s_dirty = false;
        return;
    }
    s_save_failed = !file_write_atomic(s_path, ui_text_str(&s_text), s_text.len);
    s_dirty = s_save_failed;
    if (s_save_failed) s_edit_at = timer_now();       // retry after another delay
}

PANEL_CLOSED(draw_scratchpad, "Scratchpad", DOCK_FLOATING) {
    if (!s_loaded) scratch_load();
    const u64 frame = (u64)ImGui::GetFrameCount();
    if (s_drawn_frame + 1 < frame) s_focus_req = true;     // just opened
    s_drawn_frame = frame;
    if (s_focus_req) {
        s_focus_req = false;
        ImGui::SetWindowFocus();
        ImGui::SetKeyboardFocusHere();
    }
    s_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const f32 status_h = ImGui::GetTextLineHeightWithSpacing();
    if (ui_text_editor("##scratch", &s_text, ImVec2(-FLT_MIN, -status_h), SCRATCH_MAX, true, true)) {
        s_dirty = true;
        s_edit_at = timer_now();
        app_wake_in(SAVE_DELAY);
    }
    if (!s_path[0]) ImGui::TextDisabled("Not saved: this is a scratch run (--ini none).");
    else if (s_read_only) ImGui::TextDisabled("Not saved: %s can't be read or replaced.", s_path);
    else if (s_save_failed) ImGui::TextDisabled("Couldn't save %s, retrying.", s_path);
    else ImGui::TextDisabled("%s%s", s_dirty ? "Saving to " : "Autosaves to ", s_path);
}

void scratchpad_toggle() {
    PanelReg* p = &draw_scratchpad_panel;
    if (!p->open) p->open = true;
    else if (!s_focused) s_focus_req = true;
    else p->open = false;
    app_wake();
}

// Saves once the typing pauses, and right away when the window was closed.
APP_HOOK(scratchpad_frame, HOOK_FRAME) {
    if (!s_dirty) return;
    const f64 due = s_edit_at + SAVE_DELAY;
    if (!draw_scratchpad_panel.open || timer_now() >= due) scratch_save();
    else app_wake_in(due - timer_now());
}

APP_HOOK(scratchpad_shutdown, HOOK_SHUTDOWN) { scratch_save(); }
