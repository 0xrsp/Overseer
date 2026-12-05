// Security review: text parsers fed by models, web pages and child processes (markdown, highlighter, diff,
// accessibility snapshot, VT) on inputs that used to take quadratic time or mislead the user.
#include "browser/ax_snapshot.h"
#include "core/json.h"
#include "core/timer.h"
#include "test.h"
#include "test_term_util.h"
#include "text/diff.h"
#include "text/highlight.h"
#include "text/markdown.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Generous: every case is linear now; the quadratic versions took from seconds to minutes.
static constexpr f64 SEC_SLOW_S = 2.0;

static void sec_puts(Vec<char>* o, const char* s) { buf_append(o, s, (u32)strlen(s)); }

static void sec_repeat(Vec<char>* o, const char* s, u32 times) {
    const u32 n = (u32)strlen(s);
    for (u32 i = 0; i < times; ++i) buf_append(o, s, n);
}

static f64 sec_md(MdDoc* d, const Vec<char>* s) {
    const f64 t0 = timer_now();
    CHECK(md_parse(d, s->data, s->count));
    return timer_now() - t0;
}

TEST(test_sec_md_quadratic, "sec: markdown inline worst cases stay linear") {
    MdDoc d = {};
    Vec<char> s = {};
    f64 t;

    // Bare link followed by 200k ')': the balance was recounted for every trimmed ')'.
    sec_puts(&s, "x https://a");
    sec_repeat(&s, ")", 200000);
    t = sec_md(&d, &s);
    CHECKF(t < SEC_SLOW_S, "trailing parens: %.2f s", t);
    CHECK(d.links.count == 1 && d.links.data[0].url_len == 9 && !memcmp(md_buf(&d, d.links.data[0].url), "https://a", 9));

    // 200k open brackets, then 50k links: each link deactivated every bracket below it again.
    s.count = 0;
    sec_repeat(&s, "[", 200000);
    sec_repeat(&s, "[a](u)", 50000);
    t = sec_md(&d, &s);
    CHECKF(t < SEC_SLOW_S, "brackets: %.2f s", t);
    CHECK(d.links.count == 50000);

    // Link titles in parentheses that never close: each "]" scanned to the end of the paragraph.
    s.count = 0;
    sec_repeat(&s, "[](a (", 60000);
    buf_append(&s, ")", 1);
    t = sec_md(&d, &s);
    CHECKF(t < SEC_SLOW_S, "open titles: %.2f s", t);
    CHECK(d.links.count == 0);

    // Unmatched backtick runs of ever new lengths (only lengths <= 32 open code spans now).
    s.count = 0;
    for (u32 n = 1; n <= 700; ++n) {
        for (u32 k = 0; k < n; ++k) buf_append(&s, "`", 1);
        buf_append(&s, "x", 1);
    }
    t = sec_md(&d, &s);
    CHECKF(t < SEC_SLOW_S, "backtick runs: %.2f s", t);

    // Normal links, titles and code spans still work.
    s.count = 0;
    const char* ok = "[t](http://x \"title\") [u](y (paren)) ``a`b`` https://e.com/(x)).";
    sec_puts(&s, ok);
    sec_md(&d, &s);
    CHECK(d.links.count == 3);
    bool code = false;
    for (u32 i = 0; i < d.spans.count; ++i)
        if ((d.spans.data[i].style & MD_CODE_SPAN) && d.spans.data[i].len == 3 && !memcmp(md_buf(&d, d.spans.data[i].text), "a`b", 3))
            code = true;
    CHECK(code);
    if (d.links.count == 3) CHECK(d.links.data[2].url_len == 17 && !memcmp(md_buf(&d, d.links.data[2].url), "https://e.com/(x)", 17));
    md_free(&d);
    vec_free(&s);
}

TEST(test_sec_md_fuzz, "sec: markdown on random markup-heavy input") {
    static const char ALPHA[] = "[]()<>`*_~!\\&#;:/.\"' -|>\nhttps:/w.x1\t";
    char buf[1024];
    u32 seed = 99;
    MdDoc d = {};
    u32 parsed = 0;
    for (u32 it = 0; it < 3000; ++it) {
        seed = seed * 1664525u + 1013904223u;
        const u32 n = (seed >> 8) % sizeof(buf);
        for (u32 i = 0; i < n; ++i) {
            seed = seed * 1664525u + 1013904223u;
            buf[i] = ALPHA[(seed >> 16) % (sizeof(ALPHA) - 1)];
        }
        if (!md_parse(&d, buf, n)) continue;
        ++parsed;
        bool sane = true;   // every span / link points inside the buffer
        for (u32 i = 0; i < d.spans.count; ++i) {
            const MdSpan* sp = &d.spans.data[i];
            if ((u64)sp->text + sp->len > d.buf.count || sp->link > d.links.count) sane = false;
        }
        for (u32 i = 0; i < d.links.count; ++i)
            if ((u64)d.links.data[i].url + d.links.data[i].url_len > d.buf.count) sane = false;
        CHECK(sane);
        if (!sane) break;
    }
    CHECK(parsed == 3000);
    md_free(&d);
}

TEST(test_sec_hl_markdown_brackets, "sec: markdown highlighting of '[[[[...' stays linear") {
    Vec<char> s = {};
    sec_repeat(&s, "[", 300000);
    Vec<HlSpan> spans = {};
    const f64 t0 = timer_now();
    CHECK(hl_tokenize(HL_MARKDOWN, s.data, s.count, &spans));
    const f64 t = timer_now() - t0;
    CHECKF(t < SEC_SLOW_S, "%.2f s", t);
    CHECK(spans.count == 0);
    // Links are still found.
    spans.count = 0;
    const char* line = "a [[x](y) b [c] [d](e)";
    CHECK(hl_tokenize(HL_MARKDOWN, line, (u32)strlen(line), &spans));
    CHECKF(spans.count == 2 && spans.data[0].start == 2 && spans.data[0].len == 7 && spans.data[0].cls == HL_ATTR &&
               spans.data[1].start == 16 && spans.data[1].len == 6,
           "spans %u", spans.count);
    vec_free(&spans);
    vec_free(&s);
}

// Two different lines with the same 64-bit FNV-1a hash (a Joux multicollision on the low 32 bits, then a
// subset-sum match on the high bits): the diff compares lines by this hash.
static const char SEC_COLLIDE_A[] =
    "sGVxwu5Zg0HDJ9vc6Tx0VammGQeMcQTrU9u29pQMjygMAqPRUjiDj4QDR1MF1HbL7CidXTGDc0rjF9Reml1lwh31npTUIKGaWUSx7F4B9ZWthl3SKZilt5HNtxGsFEp2BeSslkDsFrk6xobT";
static const char SEC_COLLIDE_B[] =
    "sGVxwu5Zg0HDohTINJvBaMvQGQeMcQEfyhWfHvIQA9gMAqPRK5Dn2XLmWJjIpbDE8pgx8E15mD6xJmMuEysjLid9S6biNPbRGIKHNigox48LGUx6Srilt5HNtxGsFEOPFqSd6947kMnTU9Tn";

static u64 sec_fnv(const char* s) {
    u64 h = 0xcbf29ce484222325ull;
    for (; *s; ++s) h = (h ^ (u8)*s) * 0x100000001b3ull;
    return h;
}

TEST(test_sec_diff_hash_collision, "sec: diff never shows a changed line as unchanged (hash collision)") {
    CHECK(strcmp(SEC_COLLIDE_A, SEC_COLLIDE_B) != 0 && sec_fnv(SEC_COLLIDE_A) == sec_fnv(SEC_COLLIDE_B));
    char a[512], b[512];
    snprintf(a, sizeof(a), "same\n%s\nend\n", SEC_COLLIDE_A);
    snprintf(b, sizeof(b), "same\n%s\nend\n", SEC_COLLIDE_B);
    DiffResult r = {};
    CHECK(diff_lines(&r, a, (u32)strlen(a), b, (u32)strlen(b), 3));
    u32 del = 0, ins = 0, bad = 0, ai = 0, bi = 0;
    for (u32 i = 0; i < r.ops.count; ++i) {
        const DiffOp* op = &r.ops.data[i];
        if (op->kind == DIFF_DELETE) ++del;
        if (op->kind == DIFF_INSERT) ++ins;
        if (op->kind != DIFF_INSERT && op->a_line != ai++) ++bad;     // the script still replays a and b
        if (op->kind != DIFF_DELETE && op->b_line != bi++) ++bad;
        if (op->kind == DIFF_EQUAL) {
            const DiffLine* x = &r.a.data[op->a_line];
            const DiffLine* y = &r.b.data[op->b_line];
            if (x->len != y->len || memcmp(a + x->off, b + y->off, x->len)) ++bad;
        }
    }
    CHECKF(del == 1 && ins == 1 && !bad && ai == r.a.count && bi == r.b.count, "del %u ins %u bad %u", del, ins, bad);
    Vec<char> u = {};
    diff_unified(&r, a, b, "a", "b", &u);
    buf_append(&u, "", 0);
    char want[256];
    snprintf(want, sizeof(want), "+%s\n", SEC_COLLIDE_B);
    CHECK(u.data && strstr(u.data, want) != nullptr);
    vec_free(&u);
    diff_free(&r);
}

TEST(test_sec_ax_long_names, "sec: AX snapshot: long repeated names don't make the redundancy check quadratic") {
    // A group named "aaa…a" (20k) with 300 text children "aaa…ab" (5k each): a naive search per child is ~1e8 steps.
    Vec<char> j = {};
    sec_puts(&j, "{\"nodes\":[{\"nodeId\":\"1\",\"ignored\":false,\"role\":{\"type\":\"role\",\"value\":\"group\"},"
                 "\"name\":{\"type\":\"computedString\",\"value\":\"");
    sec_repeat(&j, "a", 20000);
    sec_puts(&j, "\"},\"childIds\":[");
    for (u32 i = 0; i < 300; ++i) buf_printf(&j, "%s\"%u\"", i ? "," : "", i + 2);
    sec_puts(&j, "],\"backendDOMNodeId\":1}");
    for (u32 i = 0; i < 300; ++i) {
        buf_printf(&j, ",{\"nodeId\":\"%u\",\"ignored\":false,\"role\":{\"type\":\"internalRole\",\"value\":\"StaticText\"},"
                       "\"name\":{\"type\":\"computedString\",\"value\":\"", i + 2);
        sec_repeat(&j, "a", 5000);
        buf_printf(&j, "b\"},\"parentId\":\"1\",\"childIds\":[],\"backendDOMNodeId\":%u}", i + 2);
    }
    sec_puts(&j, "]}");
    JsonDoc check = {};
    CHECK(json_parse(&check, j.data, j.count));
    json_free(&check);
    Vec<char> out = {};
    AxSnapshotStats st;
    char err[128];
    const f64 t0 = timer_now();
    CHECKF(ax_snapshot_build(j.data, j.count, nullptr, &out, &st, err, sizeof(err)), "%s", err);
    const f64 t = timer_now() - t0;
    CHECKF(t < SEC_SLOW_S, "%.2f s", t);
    CHECKF(st.lines >= 2 && out.data && strstr(out.data, "- text: aaa"), "lines %u", st.lines);
    vec_free(&out);
    vec_free(&j);
}

TEST(test_sec_term_hostile, "sec: VT: clipboard / hyperlink OSC ignored, huge REP / params / OSC bounded") {
    Term t;
    CHECK(term_init(&t, 80, 24, 100));
    feed(&t, "\x1b]52;c;SGVsbG8=\x07\x1b]8;;https://evil.example/\x07link\x1b]8;;\x1b\\");
    CHECK(!t.title[0] && !t.reply.count && !strcmp(row_str(&t, 0), "link"));
    // REP with a count far past the parameter limit: at most a screenful.
    const f64 t0 = timer_now();
    for (u32 i = 0; i < 2000; ++i) feed(&t, "x\x1b[99999999999999999999b");
    CHECKF(timer_now() - t0 < SEC_SLOW_S, "REP");
    CHECK(t.cursor.x < t.cols && t.cursor.y < t.rows);
    // 10k parameters, a 10k-byte OSC title, then normal output still works.
    Vec<char> s = {};
    sec_puts(&s, "\x1b[");
    sec_repeat(&s, "38;2;", 2000);
    sec_puts(&s, "m\x1b]2;");
    sec_repeat(&s, "T", 10000);
    sec_puts(&s, "\x07\x1b[2J\x1b[Hok");
    term_feed(&t, (const u8*)s.data, s.count);
    CHECK(strlen(t.title) < TERM_TITLE_MAX && t.title[0] == 'T');
    CHECK(!strcmp(row_str(&t, 0), "ok"));
    vec_free(&s);
    term_free(&t);
}
