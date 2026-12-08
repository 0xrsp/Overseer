// Small shared widgets (app/ui_widgets.h): text helpers, color chips, secret input, growable text editor.
#include "app/ui_widgets.h"
#include "agent/fsutil.h"
#include "app/cef_browser.h"
#include "app/editor_window.h"
#include "app/image_preview.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/session_ui.h"
#include "ce/editor_files.h"
#include "zc/pathsafe.h"
#include "zc/shellopen.h"
#include "zc/str.h"
#include "llm/transcript.h"
#include "project/paths.h"
#include "imgui_internal.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// ---- text / layout ---------------------------------------------------------------------------------------

// Palette colors with fallbacks, so widgets stay readable before the theme filled g_pal.
ImVec4 ui_col_dim() { return g_pal.on_surface_variant.w > 0 ? g_pal.on_surface_variant : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled); }
ImVec4 ui_col_error() { return g_pal.error.w > 0 ? g_pal.error : ImVec4(0.93f, 0.33f, 0.31f, 1); }
ImVec4 ui_col_warn() { return g_pal.warn.w > 0 ? g_pal.warn : ImVec4(0.95f, 0.70f, 0.25f, 1); }
ImVec4 ui_col_ok() { return g_pal.ok.w > 0 ? g_pal.ok : ImVec4(0.42f, 0.80f, 0.37f, 1); }

void ui_colored_wrapped(ImVec4 col, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

void ui_hint(const char* text) { ui_colored_wrapped(ui_col_dim(), text); }

void ui_help_marker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled(ICON_INFO);
    theme_help(text);
}

void ui_row_label(const char* label, f32 label_w) {
    ImGui::AlignTextToFramePadding();
    const f32 y0 = ImGui::GetCursorScreenPos().y;
    ImGui::TextUnformatted(label);
    ui_jump_check(label, y0, y0 + ImGui::GetFrameHeight());
    ImGui::SameLine(label_w);
}

void ui_row_indent(f32 label_w) { ImGui::SetCursorPosX(label_w); }

f32 ui_field_w(f32 label_w, f32 want_em) {
    const f32 fs = ImGui::GetFontSize();
    const f32 left = ImGui::GetContentRegionAvail().x - (label_w - ImGui::GetCursorPosX());
    return floorf(fmaxf(fs * 6.0f, fminf(fs * want_em, left)));
}

void ui_next_window_size(f32 w_em, f32 h_em) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const f32 fs = ImGui::GetFontSize();
    const ImVec2 size(floorf(fminf(fs * w_em, vp->WorkSize.x * 0.9f)), floorf(fminf(fs * h_em, vp->WorkSize.y * 0.9f)));
    ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
}

bool ui_danger_button(const char* label, ImVec2 size) { return ui_button(label, UI_BTN_DANGER, size); }

void ui_open_folder(const char* path8) {
    if (!path8 || !path8[0]) return;
    // "explore" only ever browses: never a program picked for the name.
    if (!path_abs_safe(path8) || !shell_explore(path8)) sessui_flash("Couldn't open the folder in Explorer.", true);
}

void ui_open_url(const char* url) {
    if (!url_web_safe(url) || !shell_open(url)) sessui_flash("Couldn't open the web browser.", true);
}

bool ui_open_url_in_browser(const char* url) {
    if (!url || !url_web_safe(url)) {
        sessui_flash("This link can't be opened in the browser.", true);
        return false;
    }
    const u8 st = browser_state();
    if (st != BROWSER_READY) {
        sessui_flash(st == BROWSER_UNAVAILABLE ? "Integrated browser is unavailable." : "Integrated browser is still starting.", true);
        return false;
    }
    const i32 a = g_sessions.active;
    const char* project = (a >= 0 && (u32)a < g_sessions.count) ? g_sessions.open[a].project : "";
    u32 tab = browser_tab_create(url, project, false);
    if (!tab && *project) tab = browser_tab_create(url, "", false);
    if (!tab) {
        BrowserTabInfo tabs[BROWSER_MAX_TABS];
        const bool full = browser_tab_list(tabs, BROWSER_MAX_TABS) >= BROWSER_MAX_TABS;
        sessui_flash(full ? "Too many browser tabs open." : "Couldn't open link in the integrated browser.", true);
        return false;
    }
    panel_focus("Browser");
    return true;
}

// The last path component has a ".ext" (path_opens_as_program refuses names without one).
static bool has_extension(const char* path) {
    const char* dot = nullptr;
    for (const char* p = path; *p; ++p) {
        if (*p == '.') dot = p;
        else if (*p == '\\' || *p == '/' || *p == ':') dot = nullptr;
    }
    return dot && dot[1];
}

void ui_open_file_external(const char* path8) {
    if (!path8 || !path8[0]) return;
    char err[PATH_CAP + 64];
    if (!path_abs_safe(path8)) {
        sessui_flash("This file name can't be opened safely.", true);
    } else if (path_opens_as_program(path8)) {
        // Runnable types, "{CLSID}" handlers, stream names and names without a type (Windows would ask which
        // program, and the type list can't vouch for them): select the file in Explorer instead.
        const bool shown = shell_select_in_folder(path8, err, sizeof(err));
        const char* why = has_extension(path8) ? "Shown in Explorer: opening this file type would run it."
                                               : "Shown in Explorer: files without a type aren't opened from here.";
        sessui_flash(shown ? why : "Couldn't show the file in Explorer.", !shown);
    } else if (!shell_open(path8)) {
        sessui_flash("No program is set to open this file type.", true);
    }
}

bool ui_open_image(const char* path8) {
    if (!path8 || !path8[0] || !path_abs_safe(path8)) return false;
    constexpr u64 IMAGE_VIEW_MAX = 18 * MiB;        // its base64 stays under the image cache's 24 MiB limit
    Vec<char> bytes = {}, b64 = {};
    char err[160];
    bool ok = fs_read(path8, &bytes, IMAGE_VIEW_MAX, err, sizeof(err));
    const char* mime = ok ? media_sniff(bytes.data, bytes.count) : nullptr;
    ok = mime && !strncmp(mime, "image/", 6);
    if (ok) {
        base64_encode(bytes.data, bytes.count, &b64);
        ok = b64.count > 0;
    }
    if (ok) {
        const char* name = path8;
        for (const char* p = path8; *p; ++p)
            if (*p == '\\' || *p == '/') name = p + 1;
        image_viewer_open(b64.data, name);
    }
    vec_free(&bytes);
    vec_free(&b64);
    return ok;
}

void ui_open_file(const char* path8, u32 line) {
    if (!path8 || !path8[0]) return;
    if (!path_abs_safe(path8)) {
        sessui_flash("This file name can't be opened safely.", true);
        return;
    }
    if (editor_supports_file(path8) && editor_open_file(path8, line)) return;
    ui_open_file_external(path8);
}

void ui_time_ago(u64 unix_ms, char* out, u32 cap) {
    if (!unix_ms) {
        str_copy(out, cap, "never");
        return;
    }
    const u64 now = tr_now_ms();
    const u64 s = now > unix_ms ? (now - unix_ms) / 1000 : 0;
    if (s < 60) str_copy(out, cap, "just now");
    else if (s < 3600) snprintf(out, cap, "%u min ago", (u32)(s / 60));
    else if (s < 86400) snprintf(out, cap, "%u h ago", (u32)(s / 3600));
    else if (s < 2 * 86400) str_copy(out, cap, "yesterday");
    else if (s < 7 * 86400) snprintf(out, cap, "%u days ago", (u32)(s / 86400));
    else {
        const __time64_t t = (__time64_t)(unix_ms / 1000);
        struct tm tm = {};
        if (_localtime64_s(&tm, &t) || !strftime(out, cap, "%d %b %Y", &tm)) str_copy(out, cap, "long ago");
    }
}

void ui_fmt_tokens(u64 n, char* out, u32 cap) {
    if (n < 1000) snprintf(out, cap, "%llu", (unsigned long long)n);
    else if (n < 1000000) snprintf(out, cap, "%.1fk", (f64)n / 1e3);
    else if (n < 1000000000) snprintf(out, cap, "%.1fM", (f64)n / 1e6);
    else snprintf(out, cap, "%.1fG", (f64)n / 1e9);
}

void ui_fmt_bytes(u64 bytes, char* out, u32 cap) {
    if (bytes < 1024) snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    else if (bytes < 1024 * 1024) snprintf(out, cap, "%.1f KB", (f64)bytes / 1024.0);
    else if (bytes < 1024ull * 1024 * 1024) snprintf(out, cap, "%.1f MB", (f64)bytes / (1024.0 * 1024.0));
    else snprintf(out, cap, "%.2f GB", (f64)bytes / (1024.0 * 1024.0 * 1024.0));
}

// ---- color chips -------------------------------------------------------------------------------------------

static const u32 CHIP_RGB[UI_CHIP_PRESETS] = {
    0x4C8DF6, 0x9B6BF2, 0xE5609B, 0xE5534B, 0xF08C2E, 0xD9B024, 0x4DB85F, 0x2BB3A6, 0x3AA8D8, 0x8A8F98,
};

u32 ui_chip_preset(u32 i) {
    const u32 c = CHIP_RGB[i % UI_CHIP_PRESETS];
    return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 0xFF);
}

static u32 chip_or_default(u32 color) { return color ? color : ui_chip_preset(UI_CHIP_PRESETS - 1); }

void ui_chip(u32 color) {
    const f32 h = ImGui::GetTextLineHeight();
    const f32 side = floorf(h * 0.72f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 dy = floorf((ImGui::GetTextLineHeight() - side) * 0.5f);
    ImGui::Dummy(ImVec2(side, h));
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + dy), ImVec2(p.x + side, p.y + dy + side), chip_or_default(color),
                                              floorf(side * 0.25f));
}

bool ui_color_chip_edit(const char* id, u32* color) {
    ImGui::PushID(id);
    const f32 side = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##chip", ImVec2(side, side));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 inset = floorf(side * 0.18f);
    dl->AddRectFilled(ImVec2(p.x + inset, p.y + inset), ImVec2(p.x + side - inset, p.y + side - inset), chip_or_default(*color),
                      floorf(side * 0.15f));
    if (ImGui::IsItemHovered())
        dl->AddRect(p, ImVec2(p.x + side, p.y + side), ImGui::GetColorU32(ImGuiCol_Border), ImGui::GetStyle().FrameRounding);
    ui_item_tooltip("Color");
    if (clicked) ImGui::OpenPopup("##chip_popup");
    bool changed = false;
    if (ImGui::BeginPopup("##chip_popup")) {
        const f32 cell = ImGui::GetFrameHeight();
        for (u32 i = 0; i < UI_CHIP_PRESETS; ++i) {
            if (i % 5) ImGui::SameLine();
            ImGui::PushID((int)i);
            const u32 c = ui_chip_preset(i);
            if (ImGui::ColorButton("##preset", ImGui::ColorConvertU32ToFloat4(c), ImGuiColorEditFlags_NoTooltip, ImVec2(cell, cell))) {
                *color = c;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::Separator();
        ImVec4 v = ImGui::ColorConvertU32ToFloat4(chip_or_default(*color));
        f32 rgb[3] = { v.x, v.y, v.z };
        ImGui::SetNextItemWidth(cell * 5.0f + ImGui::GetStyle().ItemSpacing.x * 4.0f);
        if (ImGui::ColorPicker3("##custom", rgb, ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoInputs)) {
            *color = ImGui::ColorConvertFloat4ToU32(ImVec4(rgb[0], rgb[1], rgb[2], 1.0f));
            changed = true;
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return changed;
}

// ---- secret input ------------------------------------------------------------------------------------------

bool ui_secret_input(const char* id, const char* hint, char* buf, u32 cap, f32 width) {
    ImGui::SetNextItemWidth(width);
    const bool changed = ImGui::InputTextWithHint(id, hint, buf, cap, ImGuiInputTextFlags_Password | ImGuiInputTextFlags_AutoSelectAll |
                                                  ImGuiInputTextFlags_NoUndoRedo);
    // ImGui keeps its own copies of the text while editing (and after, until another field is edited): wipe them
    // when the field lets go. (stb's undo buffer is out of reach.)
    if (ImGui::IsItemDeactivated())
        if (ImGuiInputTextState* s = ImGui::GetInputTextState(ImGui::GetItemID())) {
            ImVector<char>* copies[] = { &s->TextA, &s->TextToRevertTo, &s->CallbackTextBackup };
            for (ImVector<char>* v : copies)
                if (v->Data) SecureZeroMemory(v->Data, (size_t)v->Capacity);
            s->TextLen = 0;
            s->ID = 0;      // the next activation copies the field from `buf` again instead of reusing this state
        }
    return changed;
}

// ---- growable text editor --------------------------------------------------------------------------------

bool ui_text_set(UiText* t, const char* s, u32 len) {
    if (!s) len = 0;
    if (len + 1 > t->cap) {
        u32 cap = t->cap ? t->cap : 1024;
        while (cap < len + 1) cap *= 2;
        char* p = (char*)realloc(t->data, cap);
        if (!p) return false;
        t->data = p;
        t->cap = cap;
    }
    if (len) memcpy(t->data, s, len);
    t->data[len] = 0;
    t->len = len;
    return true;
}

void ui_text_free(UiText* t) {
    free(t->data);
    *t = {};
}

const char* ui_text_str(const UiText* t) { return t->data ? t->data : ""; }

namespace {
struct TextResizeCtx {
    UiText* t;
    u32 max_bytes;
};
}  // namespace

static int text_resize_cb(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag != ImGuiInputTextFlags_CallbackResize) return 0;
    TextResizeCtx* c = (TextResizeCtx*)d->UserData;
    const u32 want = (u32)d->BufTextLen + 1;
    if (want > c->t->cap && want <= c->max_bytes) {
        u32 cap = c->t->cap * 2;
        if (cap < want) cap = want;
        if (cap > c->max_bytes) cap = c->max_bytes;
        if (char* p = (char*)realloc(c->t->data, cap)) {
            c->t->data = p;
            c->t->cap = cap;
        }
    }
    // Not grown (limit / out of memory): ImGui cuts the text to the current buffer.
    d->Buf = c->t->data;
    d->BufSize = (int)c->t->cap;
    return 0;
}

bool ui_text_editor(const char* id, UiText* t, ImVec2 size, u32 max_bytes, bool mono, bool wrap) {
    if (!t->data && !ui_text_set(t, "", 0)) return false;
    TextResizeCtx ctx = { t, max_bytes };
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_AllowTabInput;
    if (wrap) flags |= ImGuiInputTextFlags_WordWrap;
    if (mono && g_fonts.mono) ImGui::PushFont(g_fonts.mono, 0.0f);
    const bool changed = ImGui::InputTextMultiline(id, t->data, t->cap, size, flags, text_resize_cb, &ctx);
    if (mono && g_fonts.mono) ImGui::PopFont();
    if (changed) t->len = (u32)strlen(t->data);
    return changed;
}
