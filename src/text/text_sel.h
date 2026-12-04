#pragma once
// Mouse selection over laid-out text (the chat view, app/text_select.cpp). Pure (no Windows / ImGui):
// tests/test_text_sel.cpp. Two points in content space, anchor and focus, select the glyphs between them in reading
// order (lines top to bottom, left to right within a line); the selected text is joined here, piece by piece, from
// the positions the renderer drew it at.
#include "core/vec.h"

struct SelPoint {
    f32 x, y;
};

// Is the glyph on the line [y0, y1) centred at x between a and b (in either order)?
bool sel_glyph_in(SelPoint a, SelPoint b, f32 y0, f32 y1, f32 x);

// How the layout started a line.
enum SelWrap : u8 {
    SEL_LINE_NEW,       // a new line in the source (or a new block)
    SEL_WRAP_SPACE,     // wrapped at spaces (dropped by the layout)
    SEL_WRAP_CHAR,      // a word broken across lines
};

// Selected text in drawing order.
struct SelText {
    Vec<char> buf;      // not NUL-terminated
    f32 y0, y1;         // line of the last piece
    f32 end_x;          // right end of the last piece
    bool any;
};
void sel_text_reset(SelText* t);    // keeps the buffer
// The selected bytes [b, e) of a piece drawn on the line [y0, y1) from x0 to x1. Pieces on the same line are joined
// as they are (a wide gap, e.g. between table cells, becomes a tab); a line below starts with a space (word wrap),
// nothing (character wrap) or a newline, two after a vertical gap (a new paragraph / message).
// space_w: width of a space in the piece's font.
void sel_text_add(SelText* t, const char* b, const char* e, f32 x0, f32 x1, f32 y0, f32 y1, u8 wrap, f32 space_w);
// The text with trailing whitespace dropped and a terminating NUL (buf.data; null when nothing / out of memory).
const char* sel_text_finish(SelText* t);
void sel_text_free(SelText* t);

// Word around byte `at` of [b, e) (letters, digits, '_', any non-ASCII byte; else the single character there).
void sel_word_bounds(const char* b, const char* e, u32 at, u32* start, u32* end);
