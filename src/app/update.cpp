// Self-update lifecycle, modal prompt and Help menu item (app/update.h, third_party/libextupdate).
#include "app/update.h"
#include "app/app.h"
#include "app/md_render.h"
#include "app/palette.h"
#include "app/panel.h"
#include "app/quit.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/toast.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "extup/extup.h"
#include "zc/str.h"
#include "imgui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char* const MODAL_TITLE = "Software Update###update_modal";

static char s_version[64];
static char s_updated_to[64];
static bool s_init_failed;
static char s_init_error[512];

static u32 s_frame_count;
static bool s_startup_done;
static bool s_shown_startup_toast;
static bool s_interactive;          // true when user clicked Check for updates or Update (never true on silent startup check)
static bool s_user_checked;         // true after an explicit check/download (shows inline status in Settings)
static bool s_cancelled_by_user;    // suppress EXTUP_ERROR ("cancelled") right after user clicked Cancel
static bool s_modal_open;
static bool s_open_popup;
static u8 s_last_state = EXTUP_IDLE;
static char s_dismissed_tag[64];    // tag dismissed with "Later" in this run
static char s_schedule_err[128];

static bool s_relaunch_pending;
static u8 s_prev_schedule = EXTUP_APPLY_NONE;

static char s_notes[16384];
static u32 s_notes_len;
static char s_notes_tag[64];

static void wake_cb(void*) { app_wake(); }

static void fmt_bytes(u64 bytes, char* out, u32 cap) {
    if (bytes < 1024) snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024 * 1024) snprintf(out, cap, "%.1f KB", (f64)bytes / 1024.0);
    else if (bytes < 1024ull * 1024 * 1024) snprintf(out, cap, "%.1f MB", (f64)bytes / (1024.0 * 1024.0));
    else snprintf(out, cap, "%.2f GB", (f64)bytes / (1024.0 * 1024.0 * 1024.0));
}

bool update_init() {
    if (!extup_module_version(app_module(), s_version, sizeof(s_version))) s_version[0] = 0;
    // Load config early (paths_init already ran) so extup_init sees persisted skip_update_tag.
    config_load(&g_config);

    char ua[96];
    snprintf(ua, sizeof(ua), "Overseer/%s", s_version[0] ? s_version : "0.0.0");

    ExtupConfig cfg = {};
    cfg.owner = "0xrsp";
    cfg.repo = "Overseer";
    cfg.current_version = s_version[0] ? s_version : nullptr;
    cfg.archive_asset = "Overseer-{version}-win-x64.zip";
    cfg.user_agent = ua;
    cfg.skip_tag = g_config.skip_update_tag[0] ? g_config.skip_update_tag : nullptr;
    cfg.notify = wake_cb;

    const u8 rc = extup_init(&cfg);
    if (rc == EXTUP_INIT_EXIT) return false;

    ExtupStatus st = {};
    extup_status(&st);
    s_last_state = st.state;
    str_copy(s_updated_to, sizeof(s_updated_to), st.updated_to);
    if (rc == EXTUP_INIT_FAILED) {
        s_init_failed = true;
        str_copy(s_init_error, sizeof(s_init_error), st.error);
    }
    return true;
}

void update_shutdown() {
    extup_shutdown();
}

const char* update_app_version() {
    return s_version[0] ? s_version : "unknown";
}

bool update_relaunch_pending() { return s_relaunch_pending; }

void update_cancel_relaunch() {
    if (!s_relaunch_pending) return;
    s_relaunch_pending = false;
    extup_schedule(s_prev_schedule);
    s_prev_schedule = EXTUP_APPLY_NONE;
}

static void open_modal() {
    s_modal_open = true;
    s_open_popup = true;
    s_schedule_err[0] = 0;
    app_wake();
}

static void refresh_notes(const char* tag) {
    if (!strcmp(s_notes_tag, tag)) return;
    str_copy(s_notes_tag, sizeof(s_notes_tag), tag);
    s_notes_len = extup_release_notes(s_notes, sizeof(s_notes));
}

void update_set_skip_tag(const char* tag) {
    const char* t = tag ? tag : "";
    str_copy(g_config.skip_update_tag, sizeof(g_config.skip_update_tag), t);
    state_config_changed();
    extup_set_skip_tag(g_config.skip_update_tag[0] ? g_config.skip_update_tag : nullptr);
    str_copy(s_dismissed_tag, sizeof(s_dismissed_tag), g_config.skip_update_tag);
}

void update_check_manual() {
    s_startup_done = true;          // manual check supersedes any pending startup check
    s_interactive = true;
    s_user_checked = true;
    s_cancelled_by_user = false;
    s_dismissed_tag[0] = 0;

    ExtupStatus st = {};
    extup_status(&st);
    if (st.state == EXTUP_AVAILABLE) {
        refresh_notes(st.tag);
        open_modal();
        return;
    }
    if (st.state == EXTUP_DOWNLOADING || st.state == EXTUP_READY || st.state == EXTUP_CHECKING || st.state == EXTUP_DISABLED) {
        open_modal();
        return;
    }
    extup_check(EXTUP_CHECK_IGNORE_SKIP);
    open_modal();
}

void update_draw_inline_controls() {
    ExtupStatus st = {};
    extup_status(&st);

    const char* btn_label = "Check for updates";
    if (st.state == EXTUP_AVAILABLE) btn_label = "View update…";
    else if (st.state == EXTUP_DOWNLOADING) btn_label = "Show download…";
    else if (st.state == EXTUP_READY) btn_label = "Install update…";

    const bool checking = st.state == EXTUP_CHECKING;
    ImGui::BeginDisabled(checking);
    if (ui_button(btn_label, st.state == EXTUP_AVAILABLE || st.state == EXTUP_READY ? UI_BTN_FILLED : UI_BTN_TONAL))
        update_check_manual();
    ImGui::EndDisabled();

    // Status text beside the button; nothing (and no SameLine) when there is nothing to say, so the
    // caller's next widget starts on its own line.
    char text[256] = {};
    ImVec4 col = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
    switch (st.state) {
        case EXTUP_CHECKING:
            snprintf(text, sizeof(text), "Checking for updates…");
            break;
        case EXTUP_AVAILABLE:
            snprintf(text, sizeof(text), "%s is available", st.tag);
            col = ui_col_ok();
            break;
        case EXTUP_DOWNLOADING: {
            char done[32], total[32];
            fmt_bytes(st.done_bytes, done, sizeof(done));
            fmt_bytes(st.download_bytes, total, sizeof(total));
            snprintf(text, sizeof(text), "Downloading %s (%s / %s)…", st.tag, done, total);
            break;
        }
        case EXTUP_READY:
            snprintf(text, sizeof(text), st.scheduled == EXTUP_APPLY_AT_NEXT_START ? "%s will install on next start" : "%s is ready to install", st.tag);
            col = ui_col_ok();
            break;
        case EXTUP_UP_TO_DATE:
            if (s_user_checked) {
                if (st.skipped && st.tag[0]) snprintf(text, sizeof(text), "Skipped %s", st.tag);
                else snprintf(text, sizeof(text), "Up to date");
            }
            break;
        case EXTUP_DISABLED:
            if (s_user_checked) snprintf(text, sizeof(text), "%s", st.error);
            break;
        case EXTUP_ERROR:
            if (s_user_checked) snprintf(text, sizeof(text), "%s", st.error);
            col = ui_col_error();
            break;
        default:
            break;
    }
    if (!text[0]) return;
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

static void close_modal() {
    s_modal_open = false;
    s_interactive = false;
    ImGui::CloseCurrentPopup();
}

static void draw_available(const ExtupStatus* st) {
    refresh_notes(st->tag);
    ImGui::PushFont(g_fonts.bold, ImGui::GetFontSize() * 1.1f);
    ImGui::Text("Overseer %s is available", st->tag);
    ImGui::PopFont();
    if (s_version[0]) ImGui::TextDisabled("You are running %s.", s_version);

    char size_buf[32];
    fmt_bytes(st->download_bytes, size_buf, sizeof(size_buf));
    char summary[160];
    if (st->files_changed && st->files_removed)
        snprintf(summary, sizeof(summary), "%u %s changed (%s download), %u removed.",
                 st->files_changed, st->files_changed == 1 ? "file" : "files", size_buf, st->files_removed);
    else if (st->files_changed)
        snprintf(summary, sizeof(summary), "%u %s changed (%s download).",
                 st->files_changed, st->files_changed == 1 ? "file" : "files", size_buf);
    else
        snprintf(summary, sizeof(summary), "%u %s removed.", st->files_removed, st->files_removed == 1 ? "file" : "files");
    if (st->url[0]) {
        // The link is a frameless button whose label sits FramePadding.y below the line top: match its baseline.
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(summary);
        ImGui::SameLine();
        if (ui_button("Release page", UI_BTN_TEXT)) ui_open_url(st->url);
    } else {
        ImGui::TextUnformatted(summary);
    }

    if (s_notes_len) {
        ImGui::Spacing();
        const f32 fs = ImGui::GetFontSize();
        const f32 notes_h = floorf(fs * 13.0f);
        if (ui_begin_pane("##update_notes", ImVec2(0.0f, notes_h))) {
            const MdCached* md = md_cache_get(0x7570646174656e74ull, s_notes, s_notes_len);
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            const f32 w = ImGui::GetContentRegionAvail().x;
            const MdDrawOpts opts = { {}, 0.92f };
            const f32 h = md_draw(md, pos, w, false, &opts);
            ImGui::SetCursorScreenPos(pos);
            ImGui::Dummy(ImVec2(w, h));
        }
        ImGui::EndChild();
    }

    ImGui::Spacing();
    if (ui_button("Update", UI_BTN_FILLED)) {
        s_interactive = true;
        s_user_checked = true;
        s_cancelled_by_user = false;
        s_schedule_err[0] = 0;
        extup_download();
    }
    ImGui::SameLine();
    if (ui_button("Skip version", UI_BTN_TONAL)) {
        update_set_skip_tag(st->tag);
        close_modal();
    }
    ImGui::SameLine();
    if (ui_button("Later", UI_BTN_TEXT) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        str_copy(s_dismissed_tag, sizeof(s_dismissed_tag), st->tag);
        close_modal();
    }
}

static void draw_downloading(const ExtupStatus* st) {
    ImGui::PushFont(g_fonts.bold, ImGui::GetFontSize() * 1.1f);
    ImGui::Text("Downloading Overseer %s…", st->tag);
    ImGui::PopFont();
    ImGui::Spacing();

    f32 frac = 0.0f;
    char overlay[96] = "Downloading…";
    if (st->download_bytes > 0) {
        frac = (f32)((f64)st->done_bytes / (f64)st->download_bytes);
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        char done[32], total[32];
        fmt_bytes(st->done_bytes, done, sizeof(done));
        fmt_bytes(st->download_bytes, total, sizeof(total));
        snprintf(overlay, sizeof(overlay), "%s / %s (%.0f%%)", done, total, (f64)frac * 100.0);
    }
    ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), overlay);
    ImGui::Spacing();
    if (ui_button("Cancel", UI_BTN_TONAL)) {
        s_cancelled_by_user = true;
        s_user_checked = false;
        extup_cancel();
        close_modal();
    }
}

static void draw_ready(const ExtupStatus* st) {
    ImGui::PushFont(g_fonts.bold, ImGui::GetFontSize() * 1.1f);
    ImGui::Text("Overseer %s is ready to install", st->tag);
    ImGui::PopFont();
    if (st->scheduled == EXTUP_APPLY_AT_NEXT_START)
        ui_hint("Scheduled to install the next time Overseer starts. You can also restart now.");
    else
        ui_hint("Overseer will apply the update and restart. If agents are running, you'll be asked before quitting.");
    if (s_schedule_err[0]) {
        ImGui::Spacing();
        ui_colored_wrapped(ui_col_error(), s_schedule_err);
    }
    ImGui::Spacing();
    if (ui_button("Restart now", UI_BTN_FILLED)) {
        s_prev_schedule = st->scheduled;
        if (extup_schedule(EXTUP_APPLY_AT_EXIT_RELAUNCH)) {
            s_relaunch_pending = true;
            close_modal();
            quit_request();
        } else {
            str_copy(s_schedule_err, sizeof(s_schedule_err), "Couldn't schedule the update (check install folder permissions).");
        }
    }
    ImGui::SameLine();
    if (ui_button("On next start", UI_BTN_TONAL)) {
        if (extup_schedule(EXTUP_APPLY_AT_NEXT_START)) {
            s_relaunch_pending = false;
            close_modal();
            char msg[128];
            snprintf(msg, sizeof(msg), "Overseer %s will install on next start.", st->tag);
            toast_show(msg, nullptr);
        } else {
            str_copy(s_schedule_err, sizeof(s_schedule_err), "Couldn't schedule the update (check install folder permissions).");
        }
    }
    ImGui::SameLine();
    if (ui_button("Later", UI_BTN_TEXT) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close_modal();
}

static void draw_modal(const ExtupStatus* st) {
    if (s_open_popup) {
        s_open_popup = false;
        if (!ImGui::IsPopupOpen(MODAL_TITLE)) ImGui::OpenPopup(MODAL_TITLE);
    }
    if (!s_modal_open && !ImGui::IsPopupOpen(MODAL_TITLE)) return;

    const f32 fs = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(floorf(fs * 34.0f), 0.0f));
    if (!ImGui::BeginPopupModal(MODAL_TITLE, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize)) return;

    switch (st->state) {
        case EXTUP_CHECKING:
            ImGui::TextUnformatted("Checking for updates…");
            ImGui::Spacing();
            if (ui_button("Cancel", UI_BTN_TONAL) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                s_cancelled_by_user = true;
                s_user_checked = false;
                extup_cancel();
                close_modal();
            }
            break;
        case EXTUP_AVAILABLE:
            draw_available(st);
            break;
        case EXTUP_DOWNLOADING:
            draw_downloading(st);
            break;
        case EXTUP_READY:
            draw_ready(st);
            break;
        case EXTUP_UP_TO_DATE:
            ImGui::PushFont(g_fonts.bold, fs * 1.1f);
            ImGui::TextUnformatted("Overseer is up to date");
            ImGui::PopFont();
            ImGui::TextDisabled("Version %s.", update_app_version());
            ImGui::Spacing();
            if (ui_button("Close", UI_BTN_FILLED) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close_modal();
            break;
        case EXTUP_DISABLED:
            ImGui::PushFont(g_fonts.bold, fs * 1.1f);
            ImGui::TextUnformatted("Updates are unavailable");
            ImGui::PopFont();
            ui_colored_wrapped(ui_col_dim(), st->error[0] ? st->error : "Updates are disabled in this build.");
            ImGui::Spacing();
            if (ui_button("Close", UI_BTN_FILLED) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close_modal();
            break;
        case EXTUP_ERROR:
            ImGui::PushFont(g_fonts.bold, fs * 1.1f);
            ImGui::TextUnformatted("Update failed");
            ImGui::PopFont();
            ui_colored_wrapped(ui_col_error(), st->error[0] ? st->error : "Couldn't check for updates.");
            ImGui::Spacing();
            if (ui_button("Try again", UI_BTN_FILLED)) {
                s_interactive = true;
                s_cancelled_by_user = false;
                extup_check(EXTUP_CHECK_IGNORE_SKIP);
            }
            ImGui::SameLine();
            if (ui_button("Close", UI_BTN_TONAL) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) close_modal();
            break;
        default:
            close_modal();
            break;
    }

    ImGui::EndPopup();
}

APP_HOOK(update_frame, HOOK_FRAME) {
    ++s_frame_count;

    // Surface a just-completed update (or failed pending apply) once the UI is up.
    if (!s_shown_startup_toast) {
        s_shown_startup_toast = true;
        if (!g_args.scripted) {
            if (s_updated_to[0]) {
                char msg[128];
                snprintf(msg, sizeof(msg), "Updated to Overseer %s", s_updated_to);
                toast_show(msg, nullptr);
            } else if (s_init_failed && s_init_error[0]) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Update couldn't be applied: %.200s", s_init_error);
                toast_show(msg, nullptr);
            }
        }
    }

    // Wait past frame 1 (first_run_frame decides whether Setup opens on frame 1) and until Setup is closed.
    if (!s_startup_done && s_frame_count >= 2 && !first_run_is_open()) {
        s_startup_done = true;
        if (g_config.check_updates && !g_args.scripted) {
            s_interactive = false;
            extup_check(0);
        }
    }

    ExtupStatus st = {};
    extup_status(&st);

    if (st.state != s_last_state) {
        s_last_state = st.state;
        if (st.state == EXTUP_AVAILABLE) {
            refresh_notes(st.tag);
            if (s_interactive || strcmp(s_dismissed_tag, st.tag) != 0) open_modal();
        } else if (st.state == EXTUP_READY) {
            open_modal();
        } else if (st.state == EXTUP_ERROR) {
            if (s_cancelled_by_user) {
                s_cancelled_by_user = false;
            } else if (s_interactive && !s_modal_open) {
                open_modal();
            }
            // Silent startup check errors are never popped up as a modal.
        }
    }

    draw_modal(&st);
}

COMMAND(cmd_check_updates, "Help", "Check for updates\xE2\x80\xA6", nullptr, "upgrade new version release download") { update_check_manual(); }

APP_HOOK(update_menu, HOOK_MENU) {
    if (!ImGui::BeginMenu("Help")) return;
    ImGui::Separator();
    MENU_COMMAND(cmd_check_updates);
    ImGui::EndMenu();
}
