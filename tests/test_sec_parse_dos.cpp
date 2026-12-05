// Security review: work and memory of pure parsers stay bounded by their input (JSON node table, html2md element
// stack lookups in tag soup, VT REP amplification).
#include "core/json.h"
#include "core/timer.h"
#include "term/term_internal.h"
#include "test.h"
#include "test_term_util.h"
#include "text/html2md.h"
#include <stdio.h>
#include <string.h>

// The unbounded versions took seconds on these inputs.
static constexpr f64 DOS_SLOW_S = 1.0;

static void dos_repeat(Vec<char>* o, const char* s, u32 times) {
    const u32 n = (u32)strlen(s);
    for (u32 i = 0; i < times; ++i) buf_append(o, s, n);
}

// ---- JSON ----------------------------------------------------------------------------------------------------

TEST(test_sec_json_node_cap, "sec: JSON documents with more than JSON_MAX_NODES values fail cleanly") {
    // "[[],[],...]" with JSON_MAX_NODES - 1 children: exactly JSON_MAX_NODES nodes (cheap to parse: no numbers).
    const u32 kids = JSON_MAX_NODES - 1;
    Vec<char> s = {};
    CHECK(vec_reserve(&s, kids * 3 + 8));
    s.data[s.count++] = '[';
    for (u32 i = 0; i < kids; ++i) {
        s.data[s.count++] = '[';
        s.data[s.count++] = ']';
        s.data[s.count++] = ',';
    }
    s.data[s.count - 1] = ']';
    JsonDoc d = {};
    const f64 t0 = timer_now();
    CHECKF(json_parse(&d, s.data, s.count), "%s", d.err);
    CHECK(d.nodes.count == JSON_MAX_NODES && d.nodes.data[0].count == kids);
    // One value more: rejected like malformed input, the table never grows past the cap.
    memcpy(s.data + s.count - 1, ",[]]", 4);
    s.count += 3;
    CHECK(!json_parse(&d, s.data, s.count));
    CHECKF(strstr(d.err, "too many values") != nullptr, "%s", d.err);
    CHECK(d.nodes.cap <= JSON_MAX_NODES);
    const f64 t = timer_now() - t0;
    CHECKF(t < DOS_SLOW_S, "%.2f s", t);
    // The document is still usable.
    CHECK(json_parse(&d, "[1,{\"a\":2}]", 11) && d.nodes.count == 4);
    json_free(&d);
    vec_free(&s);
}

// ---- html2md -------------------------------------------------------------------------------------------------

static f64 dos_h2m(const Vec<char>* html, Vec<char>* md) {
    const f64 t0 = timer_now();
    CHECK(html_to_markdown(html->data, html->count, nullptr, md));
    return timer_now() - t0;
}

TEST(test_sec_html2md_soup, "sec: html2md tag soup under a full element stack stays linear") {
    Vec<char> s = {}, md = {};
    f64 t;

    // <dt> soup: each <dt> looked for an open <dd> through the whole stack.
    dos_repeat(&s, "<span>", HTML_MAX_DEPTH - 1);
    dos_repeat(&s, "<dt>a", 500000);
    t = dos_h2m(&s, &md);
    CHECKF(t < DOS_SLOW_S, "dt soup: %.2f s", t);
    CHECK(md.data && strstr(md.data, "**a**"));

    // End tags of a name that isn't open: each walked the whole stack.
    s.count = 0;
    dos_repeat(&s, "<span>", HTML_MAX_DEPTH - 1);
    buf_append(&s, "x", 1);
    dos_repeat(&s, "</nope>", 400000);
    buf_append(&s, "y", 1);
    t = dos_h2m(&s, &md);
    CHECKF(t < DOS_SLOW_S, "unknown end tags: %.2f s", t);
    CHECK(md.data && !strcmp(md.data, "xy"));

    // <li> whose open <li> is behind a list: each walked down to the <ul>.
    s.count = 0;
    buf_append(&s, "<li><ul>", 8);
    dos_repeat(&s, "<span>", HTML_MAX_DEPTH - 2);
    dos_repeat(&s, "<li>", 500000);
    t = dos_h2m(&s, &md);
    CHECKF(t < DOS_SLOW_S, "li soup: %.2f s", t);

    // An end tag still finds its element below unclosed elements of other names.
    s.count = 0;
    buf_append(&s, "<foo hidden>", 12);
    dos_repeat(&s, "<bar>", 40);
    const char* tail = "secret</foo>shown";
    buf_append(&s, tail, (u32)strlen(tail));
    dos_h2m(&s, &md);
    CHECKF(md.data && !strcmp(md.data, "shown"), "%s", md.data ? md.data : "(null)");

    vec_free(&md);
    vec_free(&s);
}

// ---- VT REP --------------------------------------------------------------------------------------------------

TEST(test_sec_term_rep_budget, "sec: VT: REP work is bounded by the input size") {
    // Exact accounting on a screen large enough to count the repeated cells by the cursor position.
    Term t;
    CHECK(term_init(&t, 1000, 200, 0));
    Vec<char> s = {};
    buf_append(&s, "x", 1);
    dos_repeat(&s, "\x1b[65535b", 20);
    term_feed(&t, (const u8*)s.data, s.count);
    u32 cells = 1 + VT_REP_BURST;       // 20 REPs would print 1.3M cells; the burst allowance stops them
    CHECK_CURSOR(&t, cells % 1000, cells / 1000);
    // Later input pays back VT_REP_PER_BYTE cells per byte.
    feed(&t, "\x1b[65535b");
    cells += 8 * VT_REP_PER_BYTE;
    CHECK_CURSOR(&t, cells % 1000, cells / 1000);
    term_free(&t);

    // 1 MB of "x" + REP in pty-sized chunks: was a screenful (12000 cells) per 10 bytes.
    CHECK(term_init(&t, 200, 60, 100));
    s.count = 0;
    dos_repeat(&s, "x\x1b[65535b", 100000);
    const f64 t0 = timer_now();
    for (u32 off = 0; off < s.count; off += 4096) {
        const u32 n = s.count - off < 4096 ? s.count - off : 4096;
        term_feed(&t, (const u8*)s.data + off, n);
    }
    const f64 el = timer_now() - t0;
    CHECKF(el < DOS_SLOW_S, "%.2f s", el);
    CHECK(t.cursor.x < t.cols && t.cursor.y < t.rows);

    // Normal REP still repeats in full.
    feed(&t, "\x1b[2J\x1b[Hy\x1b[5b");
    CHECK_ROW(&t, 0, "yyyyyy");
    term_free(&t);
    vec_free(&s);
}
