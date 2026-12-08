#pragma once
// Small shared widgets for the app's windows (UI thread): form rows and hint text, color chips, a masked secret
// input, a growable multi-line text editor, and pickers for account / model / effort / permission mode.
#include "zc/types.h"
#include "imgui.h"

// ---- Material controls (ui_widgets_material.cpp) -------------------------------------------------------

enum UiButtonKind : u8 {
    UI_BTN_TONAL,       // neutral filled (the default ImGui::Button look)
    UI_BTN_FILLED,      // primary: the main action of a view
    UI_BTN_TEXT,        // no fill, accent text: secondary actions
    UI_BTN_DANGER,      // tonal error: destructive actions
};
bool ui_button(const char* label, u8 kind = UI_BTN_TONAL, ImVec2 size = ImVec2(0, 0));
// Icon glyph (app/icons.h) centered at c, `size` pixels.
void ui_icon(ImDrawList* dl, ImVec2 c, const char* icon, f32 size, ImU32 col);
// Square icon button, `size` 0 = frame height. `on`: selected (tonal fill). Tooltip after a short delay.
bool ui_icon_button(const char* id, const char* icon, const char* tip, f32 size = 0.0f, bool on = false, bool enabled = true);
// Full-width navigation row: icon + label (+ dim right-aligned hint, e.g. a shortcut). `selected` = tonal pill.
bool ui_nav_row(const char* id, const char* icon, const char* label, const char* hint = nullptr, bool selected = false);
// Small dim section header ("Projects"), with an optional trailing icon button (returns true when clicked).
bool ui_section_header(const char* label, const char* action_icon = nullptr, const char* action_tip = nullptr);
// Rounded "chip" combo: label + chevron, no frame until hovered. Use like BeginCombo / EndCombo.
// slot_w > 0 reserves that much room between label and chevron for the caller to draw into (`slot`; the label is
// cut first when the chip is narrowed).
struct UiChipSlot {
    ImDrawList* dl;             // the chip's window draw list (the open popup is current after the call)
    ImVec2 min, max;            // the slot (min.x == max.x when squeezed out)
    ImU32 ink;                  // the label's color (hover / open)
};
bool ui_begin_chip_combo(const char* id, const char* label, f32 width = 0.0f, f32 slot_w = 0.0f, UiChipSlot* slot = nullptr);
// ImGui::BeginCombo with a Material chevron instead of the arrow box (not with ImGuiComboFlags_WidthFitPreview).
bool ui_combo_begin(const char* id, const char* preview, ImGuiComboFlags flags = 0);
// ImGui::Begin for app dialogs (Settings, Accounts, ...): taller title row in the medium font, no collapse, no
// docking. Always pair with ImGui::End().
bool ui_begin_dialog(const char* name, bool* p_open, ImGuiWindowFlags flags = 0);
// Side pane of a dialog (lists, navigation): a filled tonal child window, no border. Pair with ImGui::EndChild.
bool ui_begin_pane(const char* id, ImVec2 size);
// Checkbox: filled primary box with an on-primary check when set, outlined when not. `mixed`: a dash in a filled
// box (some of a group set); clicking sets *v.
bool ui_checkbox(const char* label, bool* v, bool mixed = false);

// Tooltips with padding and wrapping (~30 em); use instead of ImGui::SetTooltip / SetItemTooltip / BeginTooltip.
void ui_tooltip(const char* fmt, ...) IM_FMTARGS(1);         // like SetTooltip
void ui_item_tooltip(const char* fmt, ...) IM_FMTARGS(1);    // like SetItemTooltip (last item, tooltip delay)
bool ui_begin_tooltip();                                    // like BeginTooltip; pair with ui_end_tooltip
bool ui_begin_item_tooltip();                               // like BeginItemTooltip; pair with ui_end_tooltip when true
void ui_end_tooltip();

// Hover without a box (ui_widgets_hover.cpp): marks [a, b] as the hovered row; text / icons drawn inside it after
// this call light up at the end of the frame. Use instead of a hover fill.
void ui_hot_rect(ImDrawList* dl, ImVec2 a, ImVec2 b);
// ImGui::Selectable that keeps its selection fill while hovered (ImGui swaps it for the hover color).
bool ui_selectable(const char* label, bool selected = false, ImGuiSelectableFlags flags = 0, ImVec2 size = ImVec2(0, 0));

// ---- overlay scrollbars (ui_widgets_scroll.cpp) ----------------------------------------------------------
// Every ImGui window that scrolls gets a thin overlay bar automatically (no gutter; shown while hovered / wheeled /
// dragged, fades out ~1 s later). For custom scroll areas (terminal): the bar's alpha 0..1 for area `id`, given
// whether it is active (hovered, scrolled, dragged) this frame; keeps frames coming while it fades.
f32 ui_scroll_fade(ImGuiID id, bool active);
f32 ui_scrollbar_thickness(bool wide);     // thin, or wide while the bar itself is hovered / dragged

// ---- text / layout ---------------------------------------------------------------------------------------

ImVec4 ui_col_dim();
ImVec4 ui_col_error();
ImVec4 ui_col_warn();
ImVec4 ui_col_ok();
void ui_hint(const char* text);                         // dim, wrapped
void ui_colored_wrapped(ImVec4 col, const char* text);
void ui_help_marker(const char* text);                  // "(?)" on the same line, tooltip on hover
// Form row: the label in the left column, the widget follows at x = label_w (relative to the window).
void ui_row_label(const char* label, f32 label_w);
void ui_row_indent(f32 label_w);
// ImGui::SeparatorText that a jump can land on (below).
void ui_separator_text(const char* label);

// Jump to a row (ui_widgets_jump.cpp; the command palette → a setting): ui_jump_arm(label), then while a window draws
// inside ui_jump_scope(true) .. (false) the first ui_row_label / ui_checkbox / ui_separator_text showing `label`
// scrolls into view and flashes. A label that doesn't show up within a second is dropped.
void ui_jump_arm(const char* label);
void ui_jump_scope(bool on);
void ui_jump_check(const char* label, f32 y0, f32 y1);      // widgets: their row spans y0..y1 (screen)
// Width for a form field: `want_em` font sizes, at most what is left after label_w on the current line.
f32 ui_field_w(f32 label_w, f32 want_em);
// First-use size (in font sizes, capped to 90 % of the main viewport) and centered position of the next window.
void ui_next_window_size(f32 w_em, f32 h_em);
bool ui_danger_button(const char* label, ImVec2 size = ImVec2(0, 0));    // error-colored text
// A folder in Explorer ("explore": never runs anything; path_abs_safe paths only). Failures are flashed.
void ui_open_folder(const char* path8);
// A web page in the default browser: url_web_safe URLs only. Failures are flashed.
void ui_open_url(const char* url);
// A web page in the integrated Browser panel (new tab in the active session's profile, focuses the panel):
// url_web_safe URLs only. Failures are flashed.
bool ui_open_url_in_browser(const char* url);
// Opens a file: supported text/markdown/code files open in Overseer's built-in pop-out editor (jumping to 1-based
// `line` when > 0); other files fall back to ui_open_file_external.
void ui_open_file(const char* path8, u32 line = 0);
// Opens a local image file in Overseer's full-window image viewer (false when not a supported / decodable image).
bool ui_open_image(const char* path8);
// Opens a file externally with its default program: types whose "open" runs code (.bat, .js, .py, .lnk, ...) are
// only selected in Explorer. Failures and reveals are flashed in the chat status line.
void ui_open_file_external(const char* path8);
// Short text for a past time: "never", "just now", "5 min ago", "3 h ago", "yesterday", "12 Mar 2026".
void ui_time_ago(u64 unix_ms, char* out, u32 cap);
// "1.2k" / "3.4M" token counts.
void ui_fmt_tokens(u64 n, char* out, u32 cap);
// "512 B" / "1.2 KB" / "3.4 MB" / "1.23 GB".
void ui_fmt_bytes(u64 bytes, char* out, u32 cap);

// ---- color chips -------------------------------------------------------------------------------------------

constexpr u32 UI_CHIP_PRESETS = 10;
u32 ui_chip_preset(u32 i);                              // 0xAABBGGRR (ImGui order), i wraps
void ui_chip(u32 color);                                // inline square, text-height, draw only
// Chip button: click opens a popup with the presets and a custom color editor. True when changed.
bool ui_color_chip_edit(const char* id, u32* color);

// ---- secret input ------------------------------------------------------------------------------------------

// Masked single-line input. The caller SecureZeroMemory's `buf` as soon as it was stored or discarded.
bool ui_secret_input(const char* id, const char* hint, char* buf, u32 cap, f32 width);

// ---- growable text editor --------------------------------------------------------------------------------

struct UiText {
    char* data;                 // NUL-terminated (malloc'ed), null until set
    u32 len, cap;
};
bool ui_text_set(UiText* t, const char* s, u32 len);
void ui_text_free(UiText* t);
const char* ui_text_str(const UiText* t);               // "" when empty
// Multi-line editor that grows up to max_bytes (longer input is cut). True when edited.
bool ui_text_editor(const char* id, UiText* t, ImVec2 size, u32 max_bytes, bool mono, bool wrap);

// ---- marquee (ui_marquee.cpp) ----------------------------------------------------------------------------

// Clock of one horizontally scrolling label or strip. Zero-init; reset it with `= {}` to start over.
struct UiMarquee {
    u64 frames;                 // display refreshes it has run
    u64 refresh;                // display refresh counter at the last call
    f64 last;                   // timer_now() of the last call, 0 = none
};
// Whole-pixel offset of content `over` px wider than its slot: hold `hold` s, glide to the end at about `speed`
// px/s, hold, glide back. Advances by the display refreshes since the last call unless `frozen`, so the steps are
// even; asks for a frame every refresh while gliding. over < 0.5 resets it to 0.
f32 ui_marquee(UiMarquee* m, f32 over, f32 speed, f64 hold, bool frozen);

// ---- pickers (ui_widgets_pickers.cpp) --------------------------------------------------------------------

const char* ui_provider_name(u8 provider);              // "Anthropic", ..., "Harness agents"
const char* ui_effort_name(u8 effort);                  // "Low", "Extra high", ...; "Default" for EFF_DEFAULT
const char* ui_mode_name(u8 mode);                      // "Plan", "Ask", "Auto-edit", "Full"
const char* ui_account_kind_name(u8 kind, u8 harness);  // "API key", "Claude Code", ...
// Accounts combo (chip + label). none_label: first item meaning "no account" (0), null = no such item.
bool ui_account_combo(const char* id, u32* account, const char* none_label, f32 width);
// Models of `account` (model_catalog) + "Other model id…". "" means `inherited` (a concrete model, shown by name);
// follow_label: last item going back to "" ("<label> (<inherited name>)"), null = none. No "Default" item.
bool ui_model_combo(const char* id, u32 account, char* model, u32 cap, const char* follow_label, const char* inherited, f32 width);
// Efforts the model accepts (its ModelCaps effort_mask; harness accounts: the agent's levels). EFF_DEFAULT means
// `inherited` (shown as that level); follow_label: last item going back to EFF_DEFAULT, null = none. A model
// without reasoning control shows a disabled combo.
bool ui_effort_combo(const char* id, u32 account, const char* model, u8* effort, const char* follow_label, u8 inherited, f32 width);
// Permission mode by name ("plan", ...). none_label: item for "" (null = none).
bool ui_mode_combo(const char* id, char* mode, u32 cap, const char* none_label, f32 width);
