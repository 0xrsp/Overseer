#pragma once
// Draws a terminal tab's Term into the current ImGui window and handles its mouse, scrollback and clipboard (from
// sane-win-term's term_view). UI thread only.
#include "core/types.h"
#include "term/term.h"

struct TermTab;
struct Pty;

struct TermView {
    u64 scroll;                 // lines scrolled back from the bottom (0 = follow output)
    bool has_sel, selecting, sel_block;
    TermPos sel_a, sel_b;       // anchor / end (absolute lines)
    u32 click_count;            // 1 / 2 / 3 (char / word / line selection)
    f64 last_click;
    f64 blink_start;            // cursor blink phase (reset on input)
    u32 cols, rows;             // size last applied to the term + pty
    bool focused;               // last focus state reported (focus events)

    // Scroll position kept on the same absolute top line while output arrives (values from the last draw).
    u64 anchor_abs;             // absolute line at the top of the view
    u64 bottom_top_abs;         // absolute line at the top when following the output (scroll == 0)
    u64 max_scroll;             // scrollback lines available
    f32 wheel_acc;              // fractional wheel lines / notches not applied yet
    // Mouse selection / reporting state.
    TermPos word_a, word_b;     // unit (word / line) under the double / triple click; dragging extends by units
    TermPos drag_pos;           // last cell the selection was updated for
    f64 autoscroll_at;          // next auto-scroll step while drag-selecting outside the grid
    u8 mouse_down;              // buttons reported as pressed to the app (bit per button, mouse mode)
    i32 mouse_col, mouse_row;   // last cell reported (motion dedupe)
    f32 sb_grab;                // scrollbar drag: grab offset inside the thumb
    bool alt_screen;            // alternate screen shown at the last draw (selection dropped on switch)
    f64 flash_until;            // visual bell
    Pty* pty_sized;             // the pty that last got the grid size (a restarted tab gets a new one)
};

void term_view_init(TermView* v);

// Fills the remaining content region of the current ImGui window with the terminal of `tab`. Resizes term + pty
// when the region's cell grid changed. `focused` = the keyboard goes to this terminal (cursor drawn solid / blinking,
// else hollow). Mouse: selection, wheel scrollback (or mouse reports), right-click copy / paste.
void term_view_draw(TermTab* tab, bool focused);

// Keyboard, routed by main_gui after the app hotkeys. term_view_key: WM_KEYDOWN / WM_SYSKEYDOWN, true when the key
// was sent (the caller then drops the WM_CHAR TranslateMessage would make). term_view_char: WM_CHAR / WM_SYSCHAR.
bool term_view_key(TermTab* tab, u32 vk, u8 mods);
void term_view_char(TermTab* tab, u32 cp, u8 mods);

bool term_view_has_selection(const TermTab* tab);
void term_view_copy(TermTab* tab);          // selection → clipboard (CF_UNICODETEXT), then clears the selection
void term_view_paste(TermTab* tab);         // clipboard → pty (input_paste)
void term_view_select_all(TermTab* tab);
void term_view_scroll(TermTab* tab, i32 lines);     // > 0 = back in history
void term_view_scroll_page(TermTab* tab, i32 pages);
void term_view_scroll_edge(TermTab* tab, bool top);

// Grid size (cells) the terminal area had at its last draw; 120 × 30 before the first one. New tabs start with it.
void term_view_last_grid(u32* cols, u32* rows);
