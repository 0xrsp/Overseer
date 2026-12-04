// Terminal view: draws a TermTab's Term with the ImGui draw list (per-cell glyph placement on a pixel-snapped grid),
// mouse selection / reporting, scrollback, clipboard, resize → term + pty (from sane-win-term).
#include "app/term_view.h"
#include "app/app.h"
#include "app/box_glyphs.h"
#include "app/term_schemes.h"
#include "app/terminal_tabs.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/timer.h"
#include "imgui.h"
#include "term/input.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

namespace {

constexpr f64 kBlinkPhase = 0.53;           // seconds on / off
constexpr f64 kBlinkIdleStop = 30.0;        // stop blinking (solid cursor) this long after the last input
constexpr const char* kWordChars = "_-./\\:~@";

// What the draw needs from the Term, copied under the shared lock so drawing runs unlocked.
struct Snapshot {
    u32 cols, rows;
    u32 modes;
    u8 cursor_shape;
    u32 cursor_x, cursor_y;
    u64 top_abs;                // absolute line of row 0
    Vec<Cell> cells;            // rows × cols
};

struct Metrics {
    f32 font_px;                // font size in pixels
    f32 cell_w, cell_h;         // whole pixels
    f32 y_off;                  // glyph line top inside the cell
    f32 ascent;
    f32 dpi;
    ImFontBaked* baked;
};

}  // namespace

static Snapshot s_snap;
static u32 s_grid_cols = 120, s_grid_rows = 30;

// ---- helpers ---------------------------------------------------------------------------------------------

static ImU32 col32(u32 rgb, u32 alpha = 255) {
    return IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, alpha);
}

static u32 mix_rgb(u32 a, u32 b, f32 t) {      // a → b by t
    u32 out = 0;
    for (u32 sh = 0; sh <= 16; sh += 8) {
        const f32 x = (f32)((a >> sh) & 0xFF), y = (f32)((b >> sh) & 0xFF);
        out |= (u32)(x + (y - x) * t + 0.5f) << sh;
    }
    return out;
}

static bool pos_less(TermPos a, TermPos b) { return a.line < b.line || (a.line == b.line && a.col < b.col); }

static bool can_input(const TermTab* tab) { return tab && tab->pty && tab->state.load() == TTS_RUNNING; }

static void send(TermTab* tab, const void* data, u32 len) {
    if (len && can_input(tab)) pty_write(tab->pty, data, len);
}

static u8 current_mods() {
    const ImGuiIO& io = ImGui::GetIO();
    return (u8)((io.KeyShift ? KMOD_SHIFT : 0) | (io.KeyAlt ? KMOD_ALT : 0) | (io.KeyCtrl ? KMOD_CTRL : 0));
}

// Typing / pasting: back to the bottom, cursor visible, selection gone.
static void after_input(TermView* v) {
    v->scroll = 0;
    v->blink_start = timer_now();
    v->has_sel = v->selecting = false;
}

static void set_scroll(TermView* v, i64 scroll) {
    if (scroll < 0) scroll = 0;
    if ((u64)scroll > v->max_scroll) scroll = (i64)v->max_scroll;
    v->scroll = (u64)scroll;
    v->anchor_abs = v->bottom_top_abs - v->scroll;
}

// ---- clipboard -------------------------------------------------------------------------------------------

static bool open_clipboard() {
    for (u32 i = 0; i < 5; ++i) {
        if (OpenClipboard((HWND)app_hwnd())) return true;
        Sleep(5);
    }
    return false;
}

static void clipboard_set(const char* s, u32 len) {
    if (!len || len > 0x7FFFFFFF) return;
    const int wn = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, nullptr, 0);
    if (wn <= 0) return;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, ((size_t)wn + 1) * sizeof(wchar_t));
    if (!h) return;
    wchar_t* w = (wchar_t*)GlobalLock(h);
    if (!w) {
        GlobalFree(h);
        return;
    }
    MultiByteToWideChar(CP_UTF8, 0, s, (int)len, w, wn);
    w[wn] = 0;
    GlobalUnlock(h);
    if (!open_clipboard()) {
        GlobalFree(h);
        return;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    CloseClipboard();
}

// Clipboard text as UTF-8 (malloc'd, caller frees); null when empty / unavailable.
static char* clipboard_get(u32* out_len) {
    *out_len = 0;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !open_clipboard()) return nullptr;
    char* s = nullptr;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* w = (const wchar_t*)GlobalLock(h)) {
            size_t wl = wcsnlen(w, GlobalSize(h) / sizeof(wchar_t));
            if (wl > 64 * MiB) wl = 64 * MiB;       // keeps the UTF-8 length well inside u32 / int
            const int n = wl ? WideCharToMultiByte(CP_UTF8, 0, w, (int)wl, nullptr, 0, nullptr, nullptr) : 0;
            if (n > 0 && (s = (char*)malloc((size_t)n + 1)) != nullptr) {
                WideCharToMultiByte(CP_UTF8, 0, w, (int)wl, s, n, nullptr, nullptr);
                s[n] = 0;
                *out_len = (u32)n;
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return s;
}

static void copy_selection(TermTab* tab, bool clear) {
    TermView* v = &tab->view;
    if (!v->has_sel) return;
    char stack[8192];
    char* buf = stack;
    AcquireSRWLockShared(&tab->lock);
    u32 len = term_text(&tab->term, v->sel_a, v->sel_b, v->sel_block, stack, sizeof(stack));
    if (len >= sizeof(stack)) {
        buf = (char*)malloc((size_t)len + 1);
        if (buf) len = term_text(&tab->term, v->sel_a, v->sel_b, v->sel_block, buf, len + 1);
    }
    ReleaseSRWLockShared(&tab->lock);
    if (buf) {
        clipboard_set(buf, (u32)strnlen(buf, (size_t)len + 1));
        if (buf != stack) free(buf);
    }
    if (clear) v->has_sel = v->selecting = false;
}

// ---- public: keyboard / clipboard / scrolling ------------------------------------------------------------

void term_view_init(TermView* v) {
    memset(v, 0, sizeof(*v));
    v->blink_start = timer_now();
    v->mouse_col = v->mouse_row = -1;
}

bool term_view_key(TermTab* tab, u32 vk, u8 mods) {
    if (!can_input(tab)) return false;
    char buf[64];
    AcquireSRWLockShared(&tab->lock);
    const u32 n = input_key(&tab->term, vk, mods, buf, sizeof(buf));
    ReleaseSRWLockShared(&tab->lock);
    if (!n) return false;
    pty_write(tab->pty, buf, n);
    after_input(&tab->view);
    return true;
}

void term_view_char(TermTab* tab, u32 cp, u8 mods) {
    if (!can_input(tab)) return;
    char buf[16];
    const u32 n = input_char(cp, mods, buf, sizeof(buf));
    if (!n) return;
    pty_write(tab->pty, buf, n);
    after_input(&tab->view);
}

bool term_view_has_selection(const TermTab* tab) { return tab && tab->view.has_sel; }

void term_view_copy(TermTab* tab) {
    if (tab) copy_selection(tab, true);
}

void term_view_paste(TermTab* tab) {
    if (!can_input(tab)) return;
    u32 len = 0;
    char* text = clipboard_get(&len);
    if (!text) return;
    const u32 cap = len + 32;       // newline normalization never grows; bracketing adds 12 bytes
    char* out = (char*)malloc(cap);
    if (out) {
        AcquireSRWLockShared(&tab->lock);
        const u32 n = input_paste(&tab->term, text, len, out, cap);
        ReleaseSRWLockShared(&tab->lock);
        if (n < cap) send(tab, out, n);
        free(out);
    }
    free(text);
    after_input(&tab->view);
}

void term_view_select_all(TermTab* tab) {
    if (!tab) return;
    TermView* v = &tab->view;
    AcquireSRWLockShared(&tab->lock);
    const u32 count = term_line_count(&tab->term), cols = tab->term.cols;
    const u64 first = term_first_abs(&tab->term);
    ReleaseSRWLockShared(&tab->lock);
    if (!count || !cols) return;
    v->sel_a = { first, 0 };
    v->sel_b = { first + count - 1, cols - 1 };
    v->sel_block = false;
    v->selecting = false;
    v->has_sel = true;
}

void term_view_scroll(TermTab* tab, i32 lines) {
    if (tab) set_scroll(&tab->view, (i64)tab->view.scroll + lines);
}

void term_view_scroll_page(TermTab* tab, i32 pages) {
    if (!tab) return;
    const i32 page = tab->view.rows > 1 ? (i32)tab->view.rows - 1 : 1;
    term_view_scroll(tab, pages * page);
}

void term_view_scroll_edge(TermTab* tab, bool top) {
    if (tab) set_scroll(&tab->view, top ? (i64)tab->view.max_scroll : 0);
}

void term_view_last_grid(u32* cols, u32* rows) {
    *cols = s_grid_cols;
    *rows = s_grid_rows;
}

// ---- glyphs ----------------------------------------------------------------------------------------------

// One glyph centered in a `span`-wide cell box at (x, y) (top of the cell). Fallback glyphs wider than the box
// are scaled down so they never spill into the neighbours; the grid never moves.
static void draw_glyph(ImDrawList* dl, const Metrics& m, f32 x, f32 y, f32 span, u32 cp, ImU32 col, bool italic) {
    const ImFontGlyph* g = m.baked->FindGlyph((ImWchar)cp);
    if (!g || !g->Visible) return;
    if (g->Colored) col |= ~IM_COL32_A_MASK;
    f32 scale = 1.0f, adv = g->AdvanceX;
    if (adv > span + 0.5f && adv > 0.0f) {
        scale = span / adv;
        adv = span;
    }
    const f32 px = floorf(x + (span - adv) * 0.5f + 0.5f);
    const f32 py = floorf(y + m.y_off + m.font_px * (1.0f - scale) * 0.5f);
    const f32 x1 = px + g->X0 * scale, x2 = px + g->X1 * scale;
    const f32 y1 = py + g->Y0 * scale, y2 = py + g->Y1 * scale;
    dl->PrimReserve(6, 4);
    if (!italic) {
        dl->PrimRectUV(ImVec2(x1, y1), ImVec2(x2, y2), ImVec2(g->U0, g->V0), ImVec2(g->U1, g->V1), col);
        return;
    }
    const f32 base = py + m.ascent, k = 0.18f;
    const f32 s1 = (base - y1) * k, s2 = (base - y2) * k;
    dl->PrimQuadUV(ImVec2(x1 + s1, y1), ImVec2(x2 + s1, y1), ImVec2(x2 + s2, y2), ImVec2(x1 + s2, y2), ImVec2(g->U0, g->V0),
                   ImVec2(g->U1, g->V0), ImVec2(g->U1, g->V1), ImVec2(g->U0, g->V1), col);
}

// ---- snapshot / resize -----------------------------------------------------------------------------------

// Copies the visible lines (with the scroll anchor applied) under the shared lock.
static bool take_snapshot(TermTab* tab, bool* bell) {
    TermView* v = &tab->view;
    Term* t = &tab->term;
    Snapshot* s = &s_snap;
    bool ok = true;
    AcquireSRWLockShared(&tab->lock);
    s->cols = t->cols;
    s->rows = t->rows;
    s->modes = t->modes;
    s->cursor_shape = t->cursor_shape;
    s->cursor_x = t->cursor.x;
    s->cursor_y = t->cursor.y;
    *bell = t->bell;
    t->bell = false;            // the UI owns clearing it (only the reader sets it, under the exclusive lock)
    const u32 count = term_line_count(t);
    const u64 first = term_first_abs(t);
    if (!s->cols || !s->rows || count < s->rows || (u64)s->cols * s->rows > 0xFFFFFFFFu ||
        !vec_reserve(&s->cells, s->cols * s->rows)) {
        ok = false;
    } else {
        const bool alt = (s->modes & MODE_ALT_SCREEN) != 0;
        if (alt != v->alt_screen) {         // screen switch: positions refer to the other buffer now
            v->alt_screen = alt;
            v->has_sel = v->selecting = false;
            v->scroll = 0;
        }
        v->max_scroll = count - s->rows;
        v->bottom_top_abs = first + v->max_scroll;
        if (v->scroll) {                    // keep the same absolute top line while output arrives
            u64 top = v->anchor_abs < first ? first : v->anchor_abs;
            v->scroll = top < v->bottom_top_abs ? v->bottom_top_abs - top : 0;
            if (v->scroll > v->max_scroll) v->scroll = v->max_scroll;
        }
        v->anchor_abs = v->bottom_top_abs - v->scroll;
        s->top_abs = v->anchor_abs;
        const u32 first_line = (u32)(s->top_abs - first);
        for (u32 y = 0; y < s->rows; ++y)
            memcpy(s->cells.data + (size_t)y * s->cols, term_line(t, first_line + y, nullptr), (size_t)s->cols * sizeof(Cell));
        s->cells.count = s->cols * s->rows;
    }
    ReleaseSRWLockShared(&tab->lock);
    return ok;
}

static void apply_grid(TermTab* tab, u32 cols, u32 rows) {
    TermView* v = &tab->view;
    const bool term_differs = tab->term.cols != cols || tab->term.rows != rows;    // only this thread resizes
    if (term_differs) {
        AcquireSRWLockExclusive(&tab->lock);
        term_resize(&tab->term, cols, rows);
        ReleaseSRWLockExclusive(&tab->lock);
    }
    if (term_differs || v->cols != cols || v->rows != rows || v->pty_sized != tab->pty) {
        v->cols = cols;
        v->rows = rows;
        v->pty_sized = tab->pty;
        if (tab->pty) pty_resize(tab->pty, cols, rows);     // after the lock: may block briefly
    }
}

// ---- mouse -----------------------------------------------------------------------------------------------

namespace {
struct Grid {
    ImVec2 origin;              // top-left of cell (0, 0)
    u32 cols, rows;
};
}  // namespace

static void mouse_cell(const Grid& g, const Metrics& m, i32* col, i32* row) {
    const ImVec2 p = ImGui::GetIO().MousePos;
    *col = (i32)floorf((p.x - g.origin.x) / m.cell_w);
    *row = (i32)floorf((p.y - g.origin.y) / m.cell_h);
}

// Absolute position of a view cell, clamped to the stored lines and columns.
static TermPos view_pos(const TermView* v, const Grid& g, i32 col, i32 row) {
    if (col < 0) col = 0;
    if (col >= (i32)g.cols) col = (i32)g.cols - 1;
    i64 line = (i64)v->anchor_abs + row;
    const i64 first = (i64)(v->bottom_top_abs - v->max_scroll), last = (i64)v->bottom_top_abs + (i64)g.rows - 1;
    if (line < first) line = first;
    if (line > last) line = last;
    return { (u64)line, (u32)col };
}

static void select_unit(TermTab* tab, TermPos p, u32 clicks, TermPos* a, TermPos* b) {
    AcquireSRWLockShared(&tab->lock);
    if (clicks == 2) term_word_at(&tab->term, p, kWordChars, a, b);
    else term_line_at(&tab->term, p, a, b);
    ReleaseSRWLockShared(&tab->lock);
}

// Drag update: the selection grows from the anchor (char) or the anchor unit (word / line) to the mouse.
static void selection_drag(TermTab* tab, TermPos p) {
    TermView* v = &tab->view;
    if (v->click_count <= 1) {
        if (p.line != v->sel_a.line || p.col != v->sel_a.col) v->has_sel = true;
        v->sel_b = p;
        return;
    }
    TermPos a, b;
    select_unit(tab, p, v->click_count, &a, &b);
    if (pos_less(p, v->word_a)) {
        v->sel_a = v->word_b;
        v->sel_b = a;
    } else {
        v->sel_a = v->word_a;
        v->sel_b = b;
    }
    v->has_sel = true;
}

static void report_mouse(TermTab* tab, u32 button, bool press, bool motion, i32 col, i32 row, u8 mods) {
    char buf[48];
    AcquireSRWLockShared(&tab->lock);
    const u32 n = input_mouse(&tab->term, button, press, motion, (u32)col, (u32)row, mods, buf, sizeof(buf));
    ReleaseSRWLockShared(&tab->lock);
    send(tab, buf, n);
}

static void send_key_n(TermTab* tab, u32 vk, u32 times) {
    char buf[16];
    AcquireSRWLockShared(&tab->lock);
    const u32 n = input_key(&tab->term, vk, 0, buf, sizeof(buf));
    ReleaseSRWLockShared(&tab->lock);
    for (u32 i = 0; i < times; ++i) send(tab, buf, n);
}

// Wheel notches → lines (3 per notch, fractional deltas accumulate). Returns whole lines, > 0 = up.
static i32 take_wheel_lines(TermView* v, f32 per_notch) {
    v->wheel_acc += ImGui::GetIO().MouseWheel * per_notch;
    const i32 lines = (i32)v->wheel_acc;
    v->wheel_acc -= (f32)lines;
    return lines;
}

static void handle_mouse_report(TermTab* tab, const Grid& g, const Metrics& m, bool hovered) {
    TermView* v = &tab->view;
    const u8 mods = current_mods();
    i32 col, row;
    mouse_cell(g, m, &col, &row);
    col = col < 0 ? 0 : (col >= (i32)g.cols ? (i32)g.cols - 1 : col);
    row = row < 0 ? 0 : (row >= (i32)g.rows ? (i32)g.rows - 1 : row);
    for (u32 b = 0; b < 3; ++b) {
        if (hovered && ImGui::IsMouseClicked((ImGuiMouseButton)b)) {
            v->mouse_down |= (u8)(1 << b);
            report_mouse(tab, b, true, false, col, row, mods);
        }
        if ((v->mouse_down & (1 << b)) && !ImGui::IsMouseDown((ImGuiMouseButton)b)) {
            v->mouse_down &= (u8)~(1 << b);
            report_mouse(tab, b, false, false, col, row, mods);
        }
    }
    if (col != v->mouse_col || row != v->mouse_row) {
        v->mouse_col = col;
        v->mouse_row = row;
        u32 held = 3;
        for (u32 b = 0; b < 3; ++b)
            if (v->mouse_down & (1 << b)) {
                held = b;
                break;
            }
        if (held < 3 || hovered) report_mouse(tab, held, held < 3, true, col, row, mods);
    }
    if (hovered && !ImGui::GetIO().KeyCtrl) {
        i32 notches = take_wheel_lines(v, 1.0f);
        for (; notches > 0; --notches) report_mouse(tab, 64, true, false, col, row, mods);
        for (; notches < 0; ++notches) report_mouse(tab, 65, true, false, col, row, mods);
    }
}

static void handle_mouse_select(TermTab* tab, const Grid& g, const Metrics& m, bool hovered) {
    TermView* v = &tab->view;
    ImGuiIO& io = ImGui::GetIO();
    i32 col, row;
    mouse_cell(g, m, &col, &row);

    // Wheel: scrollback, or arrow keys on the alternate screen (less / man / vim without mouse mode).
    if (hovered && io.MouseWheel != 0.0f && !io.KeyCtrl) {
        const i32 lines = take_wheel_lines(v, 3.0f);
        if (v->alt_screen) {
            if (lines && can_input(tab)) send_key_n(tab, lines > 0 ? IVK_UP : IVK_DOWN, (u32)abs(lines));
        } else if (lines) {
            set_scroll(v, (i64)v->scroll + lines);
        }
    }

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const u32 count = io.MouseClickedCount[ImGuiMouseButton_Left];
        const u32 clicks = count ? (count - 1) % 3 + 1 : 1;
        const TermPos p = view_pos(v, g, col, row);
        v->last_click = timer_now();
        v->selecting = true;
        v->drag_pos = p;
        if (clicks == 1 && io.KeyShift && v->has_sel) {
            v->sel_b = p;               // extend the current selection
            v->click_count = 1;
        } else if (clicks == 1) {
            v->click_count = 1;
            v->has_sel = false;
            v->sel_block = io.KeyAlt;
            v->sel_a = v->sel_b = p;
        } else {
            v->click_count = clicks;
            v->sel_block = false;
            select_unit(tab, p, clicks, &v->word_a, &v->word_b);
            v->sel_a = v->word_a;
            v->sel_b = v->word_b;
            v->has_sel = true;
        }
    }

    if (v->selecting) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            v->selecting = false;
        } else {
            // Auto-scroll while the mouse is above / below the grid.
            const f64 now = timer_now();
            if ((row < 0 || row >= (i32)g.rows) && !v->alt_screen) {
                if (now >= v->autoscroll_at) {
                    const i32 dist = row < 0 ? -row : row - (i32)g.rows + 1;
                    set_scroll(v, (i64)v->scroll + (row < 0 ? dist : -dist));
                    v->autoscroll_at = now + 0.05;
                }
                app_wake_in(0.05);
            }
            const TermPos p = view_pos(v, g, col, row < 0 ? 0 : (row >= (i32)g.rows ? (i32)g.rows - 1 : row));
            if (p.line != v->drag_pos.line || p.col != v->drag_pos.col) {
                v->drag_pos = p;
                selection_drag(tab, p);
            }
        }
    }

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (v->has_sel) copy_selection(tab, true);
        else term_view_paste(tab);
    }
}

// ---- drawing ---------------------------------------------------------------------------------------------

static bool cell_selected(const TermView* v, u64 line, u32 col, TermPos a, TermPos b) {
    if (line < a.line || line > b.line) return false;
    if (v->sel_block) {
        const u32 c0 = a.col < b.col ? a.col : b.col, c1 = a.col < b.col ? b.col : a.col;
        return col >= c0 && col <= c1;
    }
    if (line == a.line && col < a.col) return false;
    if (line == b.line && col > b.col) return false;
    return true;
}

static void draw_selection(ImDrawList* dl, const TermView* v, const Grid& g, const Metrics& m, const ColorScheme* sc) {
    if (!v->has_sel) return;
    TermPos a = v->sel_a, b = v->sel_b;
    if (v->sel_block) {
        if (a.line > b.line) {
            const u64 t = a.line;
            a.line = b.line;
            b.line = t;
        }
    } else if (pos_less(b, a)) {
        const TermPos t = a;
        a = b;
        b = t;
    }
    const ImU32 col = col32(sc->selection, 90);
    for (u32 y = 0; y < g.rows; ++y) {
        const u64 line = s_snap.top_abs + y;
        if (line < a.line || line > b.line) continue;
        u32 c0 = 0;
        while (c0 < g.cols && !cell_selected(v, line, c0, a, b)) ++c0;
        u32 c1 = c0;
        while (c1 < g.cols && cell_selected(v, line, c1, a, b)) ++c1;
        if (c1 > c0) {
            const ImVec2 p0(g.origin.x + c0 * m.cell_w, g.origin.y + y * m.cell_h);
            dl->AddRectFilled(p0, ImVec2(g.origin.x + c1 * m.cell_w, p0.y + m.cell_h), col);
        }
    }
}

static void draw_lines(ImDrawList* dl, f32 x0, f32 x1, f32 y, f32 thick, u32 attr, const Metrics& m, f32 row_y, ImU32 col) {
    if (attr & (ATTR_UNDERLINE | ATTR_DUNDERLINE)) {
        f32 uy = floorf(y + m.y_off + m.ascent + thick);
        if (attr & ATTR_DUNDERLINE) uy = floorf(row_y + m.cell_h - 3.0f * thick);
        if (uy + thick > row_y + m.cell_h) uy = row_y + m.cell_h - thick;
        dl->AddRectFilled(ImVec2(x0, uy), ImVec2(x1, uy + thick), col);
        if (attr & ATTR_DUNDERLINE) dl->AddRectFilled(ImVec2(x0, uy + 2.0f * thick), ImVec2(x1, uy + 3.0f * thick), col);
    }
    if (attr & ATTR_STRIKE) {
        const f32 sy = floorf(y + m.y_off + m.ascent * 0.62f);
        dl->AddRectFilled(ImVec2(x0, sy), ImVec2(x1, sy + thick), col);
    }
    if (attr & ATTR_OVERLINE) dl->AddRectFilled(ImVec2(x0, row_y), ImVec2(x1, row_y + thick), col);
}

static void draw_cells(ImDrawList* dl, TermTab* tab, const Grid& g, const Metrics& m, const ColorScheme* sc, bool focused) {
    TermView* v = &tab->view;
    const Snapshot& s = s_snap;
    const f64 now = timer_now();

    // Cursor: hidden by the app or when scrolled back; blinks while focused (stops after a while without input).
    bool cursor_on = (s.modes & MODE_CURSOR_VISIBLE) && v->scroll == 0 && s.cursor_y < g.rows && s.cursor_x < g.cols &&
                     tab->state.load() != TTS_EXITED && tab->state.load() != TTS_FAILED;
    if (cursor_on && focused && app_window_active()) {      // no blink (no wake-ups) in a background window
        const f64 t = now - v->blink_start;
        if (t < kBlinkIdleStop) {
            const f64 phase = fmod(t, 2.0 * kBlinkPhase);
            cursor_on = phase < kBlinkPhase;
            const f64 next = phase < kBlinkPhase ? kBlinkPhase - phase : 2.0 * kBlinkPhase - phase;
            app_wake_in(next + 0.001);
        }
    }
    const bool block_cursor = cursor_on && focused && s.cursor_shape == CURSOR_BLOCK;
    const f32 thick = floorf(m.dpi + 0.5f) < 1.0f ? 1.0f : floorf(m.dpi + 0.5f);

    for (u32 y = 0; y < g.rows; ++y) {
        const Cell* row = s.cells.data + (size_t)y * s.cols;
        const f32 ry = g.origin.y + y * m.cell_h;

        // Backgrounds, merged into runs; the default background is already there.
        u32 run_start = 0, run_rgb = sc->bg;
        for (u32 x = 0; x <= g.cols; ++x) {
            u32 rgb = sc->bg;
            if (x < g.cols) {
                const Cell& c = row[x];
                rgb = (c.attr & ATTR_INVERSE) ? term_scheme_resolve(sc, c.fg, true, (c.attr & ATTR_BOLD) != 0)
                                              : term_scheme_resolve(sc, c.bg, false, false);
            }
            if (x == g.cols || rgb != run_rgb) {
                if (run_rgb != sc->bg && x > run_start)
                    dl->AddRectFilled(ImVec2(g.origin.x + run_start * m.cell_w, ry), ImVec2(g.origin.x + x * m.cell_w, ry + m.cell_h),
                                      col32(run_rgb));
                run_start = x;
                run_rgb = rgb;
            }
        }

        // Block cursor under the glyph.
        const bool cursor_row = cursor_on && s.cursor_y == y;
        u32 cursor_span = 1;
        if (cursor_row && (row[s.cursor_x].attr & ATTR_WIDE) && s.cursor_x + 1 < g.cols) cursor_span = 2;
        const ImVec2 cur0(g.origin.x + s.cursor_x * m.cell_w, ry);
        const ImVec2 cur1(cur0.x + cursor_span * m.cell_w, ry + m.cell_h);
        if (cursor_row && block_cursor) dl->AddRectFilled(cur0, cur1, col32(sc->cursor));

        // Glyphs + decorations.
        for (u32 x = 0; x < g.cols; ++x) {
            const Cell& c = row[x];
            const u32 attr = c.attr;
            if (c.ch == CELL_WIDE_TAIL) continue;
            const bool bold = (attr & ATTR_BOLD) != 0;
            u32 fg = term_scheme_resolve(sc, c.fg, true, bold), bg = term_scheme_resolve(sc, c.bg, false, false);
            if (attr & ATTR_INVERSE) {
                const u32 t = fg;
                fg = bg;
                bg = t;
            }
            if (attr & ATTR_DIM) fg = mix_rgb(fg, bg, 0.55f);
            if (cursor_row && block_cursor && x == s.cursor_x) fg = sc->bg;
            const ImU32 fcol = col32(fg);
            const f32 cx = g.origin.x + x * m.cell_w;
            const f32 span = ((attr & ATTR_WIDE) && x + 1 < g.cols) ? 2.0f * m.cell_w : m.cell_w;
            const bool hidden = (attr & ATTR_HIDDEN) != 0;
            if (!hidden && c.ch > 0x20 && c.ch != 0x7F && !box_glyph_draw(dl, c.ch, cx, ry, span, m.cell_h, fcol)) {
                const bool italic = (attr & ATTR_ITALIC) != 0;
                draw_glyph(dl, m, cx, ry, span, c.ch, fcol, italic);
                if (bold) draw_glyph(dl, m, cx + thick, ry, span, c.ch, fcol, italic);
            }
            if (!hidden && (attr & (ATTR_UNDERLINE | ATTR_DUNDERLINE | ATTR_STRIKE | ATTR_OVERLINE)))
                draw_lines(dl, cx, cx + span, ry, thick, attr, m, ry, fcol);
        }

        // Other cursor shapes on top.
        if (cursor_row && !block_cursor) {
            const ImU32 cc = col32(sc->cursor);
            if (!focused) dl->AddRect(cur0, cur1, cc, 0.0f, thick);
            else if (s.cursor_shape == CURSOR_UNDERLINE) {
                const f32 h = floorf(m.cell_h * 0.12f) < thick ? thick : floorf(m.cell_h * 0.12f);
                dl->AddRectFilled(ImVec2(cur0.x, cur1.y - h), cur1, cc);
            } else {
                dl->AddRectFilled(cur0, ImVec2(cur0.x + 2.0f * thick, cur1.y), cc);
            }
        }
    }
}

// Overlay-style like every other scroll area (ui_scroll_fade): shown while the terminal is hovered, scrolled or the
// bar dragged, then it fades out.
static void draw_scrollbar(TermTab* tab, const ImVec2& p0, const ImVec2& p1, const Metrics& m, const ColorScheme* sc, bool area_hovered) {
    TermView* v = &tab->view;
    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("##term_sb", ImVec2(p1.x - p0.x, p1.y - p0.y));
    if (!v->max_scroll) return;
    const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
    ImGuiStorage* st = ImGui::GetStateStorage();
    const ImGuiID sb_id = ImGui::GetItemID();
    const int last = st->GetInt(sb_id, -1);
    st->SetInt(sb_id, (int)v->scroll);
    const f32 fade = ui_scroll_fade(sb_id, area_hovered || hovered || active || last != (int)v->scroll);
    if (fade <= 0.0f) return;
    const f32 track_y = p0.y + 2.0f * m.dpi, track_h = (p1.y - p0.y) - 4.0f * m.dpi;
    const f32 total = (f32)(v->max_scroll + s_snap.rows);
    f32 thumb_h = track_h * (f32)s_snap.rows / total;
    if (thumb_h < 24.0f * m.dpi) thumb_h = 24.0f * m.dpi;
    if (thumb_h > track_h) thumb_h = track_h;
    const f32 range = track_h - thumb_h;
    f32 thumb_y = track_y + range * (1.0f - (f32)v->scroll / (f32)v->max_scroll);
    const f32 my = ImGui::GetIO().MousePos.y;
    if (ImGui::IsItemActivated()) v->sb_grab = (my >= thumb_y && my < thumb_y + thumb_h) ? my - thumb_y : thumb_h * 0.5f;
    if (active && range > 0.0f) {
        f32 frac = (my - v->sb_grab - track_y) / range;
        frac = frac < 0.0f ? 0.0f : (frac > 1.0f ? 1.0f : frac);
        set_scroll(v, (i64)((1.0f - frac) * (f32)v->max_scroll + 0.5f));
        thumb_y = track_y + range * (1.0f - (f32)v->scroll / (f32)v->max_scroll);
    }
    const f32 w = ui_scrollbar_thickness(hovered || active);
    const f32 x1 = p1.x - 2.0f * m.dpi;
    const u32 alpha = (u32)((active ? 150 : (hovered ? 110 : 70)) * fade);
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(x1 - w, thumb_y), ImVec2(x1, thumb_y + thumb_h), col32(sc->fg, alpha), w * 0.5f);
}

static void compute_metrics(Metrics* m) {
    m->dpi = theme_scale() > 0.0f ? theme_scale() : 1.0f;      // DPI × interface zoom
    m->font_px = ImGui::GetFontSize();
    m->baked = ImGui::GetFontBaked();
    m->cell_w = floorf(m->baked->GetCharAdvance((ImWchar)'M') + 0.5f);
    m->cell_h = floorf(m->font_px + 0.5f);     // ImGui sizes fonts by ascent - descent: that is the line height
    if (m->cell_w < 1.0f) m->cell_w = 1.0f;
    if (m->cell_h < 1.0f) m->cell_h = 1.0f;
    m->y_off = floorf((m->cell_h - m->font_px) * 0.5f);
    m->ascent = m->baked->Ascent;
}

void term_view_draw(TermTab* tab, bool focused) {
    if (!tab) return;
    TermView* v = &tab->view;
    const f64 now = timer_now();

    if (focused != v->focused) {
        v->focused = focused;
        if (focused) v->blink_start = now;
        if (can_input(tab)) {
            char buf[8];
            AcquireSRWLockShared(&tab->lock);
            const u32 n = input_focus(&tab->term, focused, buf, sizeof(buf));
            ReleaseSRWLockShared(&tab->lock);
            send(tab, buf, n);
        }
    }

    ImGui::PushFont(g_fonts.mono, 0.0f);
    Metrics m;
    compute_metrics(&m);

    ImVec2 origin = ImGui::GetCursorScreenPos();
    origin = ImVec2(floorf(origin.x), floorf(origin.y));
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const f32 pad = floorf(4.0f * m.dpi + 0.5f), sb_w = floorf(12.0f * m.dpi + 0.5f);
    if (avail.x < sb_w + 2.0f || avail.y < 2.0f) {     // minimized / collapsed: keep the last grid
        ImGui::PopFont();
        return;
    }
    ImGui::PushID(tab);
    i32 cols = (i32)((avail.x - pad - sb_w) / m.cell_w), rows = (i32)((avail.y - 2.0f * pad) / m.cell_h);
    cols = cols < 1 ? 1 : (cols > 1000 ? 1000 : cols);
    rows = rows < 1 ? 1 : (rows > 1000 ? 1000 : rows);
    s_grid_cols = (u32)cols;
    s_grid_rows = (u32)rows;
    apply_grid(tab, (u32)cols, (u32)rows);

    const ColorScheme* sc = term_scheme_current();
    const ImVec2 area_end(origin.x + avail.x, origin.y + avail.y);
    const ImVec2 term_end(area_end.x - sb_w, area_end.y);

    // Input first, so scrolling / selection changes show in this frame.
    ImGui::InvisibleButton("##term", ImVec2(term_end.x - origin.x, avail.y),
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    Grid g = { ImVec2(origin.x + pad, origin.y + pad), (u32)cols, (u32)rows };
    AcquireSRWLockShared(&tab->lock);
    const u32 modes = tab->term.modes;
    ReleaseSRWLockShared(&tab->lock);
    const bool mouse_mode = (modes & MODE_MOUSE_ANY) && can_input(tab) && !ImGui::GetIO().KeyShift;
    if (mouse_mode) {
        v->selecting = false;
        handle_mouse_report(tab, g, m, hovered);
    } else {
        if (v->mouse_down) {        // mouse mode ended (or Shift pressed) with buttons down: release them
            const i32 col = v->mouse_col < 0 ? 0 : v->mouse_col, row = v->mouse_row < 0 ? 0 : v->mouse_row;
            for (u32 b = 0; b < 3; ++b)
                if (v->mouse_down & (1 << b)) report_mouse(tab, b, false, false, col, row, 0);
            v->mouse_down = 0;
        }
        handle_mouse_select(tab, g, m, hovered);
    }

    bool bell = false;
    const bool have = take_snapshot(tab, &bell);
    if (bell) v->flash_until = now + 0.12;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(origin, area_end, true);
    dl->AddRectFilled(origin, area_end, col32(sc->bg));
    if (have) {
        g.cols = s_snap.cols < g.cols ? s_snap.cols : g.cols;
        g.rows = s_snap.rows < g.rows ? s_snap.rows : g.rows;
        draw_cells(dl, tab, g, m, sc, focused);
        draw_selection(dl, v, g, m, sc);
    }
    if (now < v->flash_until) {
        dl->AddRectFilled(origin, area_end, col32(sc->fg, 28));
        app_wake_in(v->flash_until - now);
    }
    dl->PopClipRect();

    draw_scrollbar(tab, ImVec2(term_end.x, origin.y), area_end, m, sc, hovered);
    ImGui::PopID();
    ImGui::PopFont();
}
