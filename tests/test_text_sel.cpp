// Chat text selection: reading order, word bounds, joining pieces into copied text.
#include "test.h"
#include "text/text_sel.h"
#include <string.h>

namespace {

// Lines are 20 px tall at y = 0, 20, 40, ...; glyph centres at x.
bool in(SelPoint a, SelPoint b, u32 line, f32 x) { return sel_glyph_in(a, b, line * 20.0f, line * 20.0f + 20.0f, x); }

void add(SelText* t, const char* s, f32 x0, f32 x1, f32 y0, f32 y1, u8 wrap, f32 space_w) {
    sel_text_add(t, s, s + strlen(s), x0, x1, y0, y1, wrap, space_w);
}

bool text_is(SelText* t, const char* want) {
    const char* got = sel_text_finish(t);
    return got ? !strcmp(got, want) : !want[0];
}

} // namespace

TEST(test_text_sel_order, "text_sel: glyphs between two points in reading order") {
    const SelPoint a = { 50, 25 }, b = { 30, 65 };      // line 1 from x 50 to line 3 up to x 30
    CHECK(!in(a, b, 0, 100));
    CHECK(!in(a, b, 1, 40));
    CHECK(in(a, b, 1, 60));
    CHECK(in(a, b, 2, 0));
    CHECK(in(a, b, 2, 999));
    CHECK(in(a, b, 3, 20));
    CHECK(!in(a, b, 3, 40));
    CHECK(!in(a, b, 4, 0));
    // Either order, and points on one line at different heights.
    CHECK(in(b, a, 1, 60) && in(b, a, 3, 20) && !in(b, a, 1, 40));
    const SelPoint c = { 100, 22 }, d = { 40, 38 };
    CHECK(in(c, d, 1, 70) && !in(c, d, 1, 30) && !in(c, d, 1, 110));
    // Nothing between equal points; a point right of a line's end selects from the next line on.
    CHECK(!in(a, a, 1, 60));
    const SelPoint right = { 500, 30 }, end = { 0, 80 };
    CHECK(!in(right, end, 1, 10) && in(right, end, 2, 10) && in(right, end, 3, 999));
}

TEST(test_text_sel_join, "text_sel: pieces joined with spaces, tabs and newlines") {
    SelText t = {};
    const f32 sp = 5.0f;
    // A paragraph wrapped at a space, a styled run on the same line, a character-wrapped word.
    add(&t, "hello ", 0, 30, 0, 20, SEL_LINE_NEW, sp);
    add(&t, "bold", 30, 50, 0, 20, SEL_LINE_NEW, sp);
    add(&t, "world", 0, 25, 20, 40, SEL_WRAP_SPACE, sp);
    add(&t, "abc", 0, 15, 40, 60, SEL_WRAP_CHAR, sp);
    CHECK(text_is(&t, "hello bold worldabc"));
    // Lines of a code block, then a paragraph after a gap, then table cells (a wide gap; the next cell's first line
    // sits above the last piece).
    sel_text_reset(&t);
    add(&t, "a = 1", 0, 25, 0, 20, SEL_LINE_NEW, sp);
    add(&t, "b = 2", 0, 25, 20, 40, SEL_LINE_NEW, sp);
    add(&t, "Next", 0, 20, 52, 72, SEL_LINE_NEW, sp);
    add(&t, "cell", 0, 20, 100, 120, SEL_LINE_NEW, sp);
    add(&t, "two", 0, 15, 120, 140, SEL_WRAP_SPACE, sp);
    add(&t, "next", 80, 100, 100, 120, SEL_LINE_NEW, sp);
    add(&t, "far", 150, 165, 100, 120, SEL_LINE_NEW, sp);
    CHECK(text_is(&t, "a = 1\nb = 2\n\nNext\n\ncell two\tnext\tfar"));
    // Trailing whitespace goes; nothing selected gives null.
    sel_text_reset(&t);
    add(&t, "x  ", 0, 15, 0, 20, SEL_LINE_NEW, sp);
    CHECK(text_is(&t, "x"));
    sel_text_reset(&t);
    add(&t, "  ", 0, 10, 0, 20, SEL_LINE_NEW, sp);
    CHECK(!sel_text_finish(&t));
    sel_text_free(&t);
}

TEST(test_text_sel_word, "text_sel: word bounds") {
    const char* s = "say hello_world, caf\xC3\xA9!";
    const char* e = s + strlen(s);
    u32 a, b;
    sel_word_bounds(s, e, 6, &a, &b);
    CHECK(a == 4 && b == 15);
    sel_word_bounds(s, e, 15, &a, &b);      // the comma alone
    CHECK(a == 15 && b == 16);
    sel_word_bounds(s, e, 20, &a, &b);      // inside the UTF-8 sequence
    CHECK(a == 17 && b == 22);
    sel_word_bounds(s, e, 0, &a, &b);
    CHECK(a == 0 && b == 3);
    sel_word_bounds(s, e, 99, &a, &b);
    CHECK(a == b);
}
