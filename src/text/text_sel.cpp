// Selection order and text joining (text/text_sel.h).
#include "text/text_sel.h"

// p comes before the glyph: on a line above it, or on its line left of its centre.
static bool before(SelPoint p, f32 y0, f32 y1, f32 x) { return p.y < y0 || (p.y < y1 && p.x <= x); }

bool sel_glyph_in(SelPoint a, SelPoint b, f32 y0, f32 y1, f32 x) { return before(a, y0, y1, x) != before(b, y0, y1, x); }

void sel_text_reset(SelText* t) {
    t->buf.count = 0;
    t->y0 = t->y1 = t->end_x = 0.0f;
    t->any = false;
}

static void put(SelText* t, const char* s, u32 n) { vec_append(&t->buf, s, n); }

void sel_text_add(SelText* t, const char* b, const char* e, f32 x0, f32 x1, f32 y0, f32 y1, u8 wrap, f32 space_w) {
    if (e <= b) return;
    if (t->any) {
        const f32 h = y1 - y0 > 1.0f ? y1 - y0 : 1.0f;
        if (y0 < t->y0 - 0.5f) {                        // above the last piece: the next column of a table row
            put(t, "\t", 1);
        } else if (y0 < t->y0 + 0.5f) {                 // same line
            if (x0 > t->end_x + space_w * 3.0f) put(t, "\t", 1);
        } else if (wrap != SEL_LINE_NEW && y0 < t->y1 + h * 0.35f) {
            if (wrap == SEL_WRAP_SPACE) put(t, " ", 1);
        } else {
            if (y0 > t->y1 + h * 0.35f) put(t, "\n\n", 2);
            else put(t, "\n", 1);
        }
    }
    put(t, b, (u32)(e - b));
    t->any = true;
    t->y0 = y0;
    t->y1 = y1;
    t->end_x = x1;
}

const char* sel_text_finish(SelText* t) {
    while (t->buf.count && (t->buf.data[t->buf.count - 1] == ' ' || t->buf.data[t->buf.count - 1] == '\t' ||
                            t->buf.data[t->buf.count - 1] == '\n'))
        --t->buf.count;
    if (!t->buf.count || !vec_push(&t->buf, '\0')) return nullptr;
    --t->buf.count;     // the NUL stays behind the text
    return t->buf.data;
}

void sel_text_free(SelText* t) {
    vec_free(&t->buf);
    sel_text_reset(t);
}

static bool word_byte(u8 c) { return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z'); }

void sel_word_bounds(const char* b, const char* e, u32 at, u32* start, u32* end) {
    const u32 n = (u32)(e - b);
    if (at >= n) {
        *start = *end = n;
        return;
    }
    u32 s = at, x = at;
    if (word_byte((u8)b[at])) {
        while (s > 0 && word_byte((u8)b[s - 1])) --s;
        while (x < n && word_byte((u8)b[x])) ++x;
    } else {
        x = at + 1;
    }
    *start = s;
    *end = x;
}
