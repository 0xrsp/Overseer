#include "core/timer.h"
#include "test.h"
#include "text/markdown.h"
#include <stdio.h>
#include <string.h>

// Compact structure dump: blocks as name{children} / name"spans"; styled spans as <ESXC>text</>, links as
// [text](url), breaks as |SB| / |HB|.
static void put(Vec<char>* o, const char* s) { vec_append(o, s, (u32)strlen(s)); }

static void dump_spans(const MdDoc* d, const MdBlock* b, Vec<char>* o) {
    put(o, "\"");
    for (u32 i = 0; i < b->span_count; ++i) {
        const MdSpan* s = &d->spans.data[b->span_first + i];
        if (s->kind == MD_SOFTBREAK) { put(o, "|SB|"); continue; }
        if (s->kind == MD_HARDBREAK) { put(o, "|HB|"); continue; }
        if (s->link) put(o, "[");
        if (s->style) {
            put(o, "<");
            if (s->style & MD_EM) put(o, "E");
            if (s->style & MD_STRONG) put(o, "S");
            if (s->style & MD_STRIKE) put(o, "X");
            if (s->style & MD_CODE_SPAN) put(o, "C");
            put(o, ">");
        }
        vec_append(o, md_buf(d, s->text), s->len);
        if (s->style) put(o, "</>");
        if (s->link) {
            const MdLink* l = &d->links.data[s->link - 1];
            put(o, "](");
            vec_append(o, md_buf(d, l->url), l->url_len);
            put(o, ")");
        }
    }
    put(o, "\"");
}

static void dump_block(const MdDoc* d, u32 id, Vec<char>* o, u32 depth) {
    const MdBlock* b = md_block(d, id);
    char name[64];
    static const char* const ALIGN[] = { "", "<", "^", ">" };
    switch (b->kind) {
        case MD_DOCUMENT: snprintf(name, sizeof(name), "doc"); break;
        case MD_PARAGRAPH: snprintf(name, sizeof(name), "p"); break;
        case MD_HEADING: snprintf(name, sizeof(name), "h%u", b->level); break;
        case MD_CODE:
            snprintf(name, sizeof(name), "code(%.*s%s)", (int)b->info_len, md_buf(d, b->info), (b->flags & MD_UNCLOSED) ? ",open" : "");
            break;
        case MD_QUOTE: snprintf(name, sizeof(name), "quote"); break;
        case MD_LIST:
            if (b->flags & MD_ORDERED) snprintf(name, sizeof(name), "ol%u%s", b->number, (b->flags & MD_LOOSE) ? "L" : "");
            else snprintf(name, sizeof(name), "ul%s", (b->flags & MD_LOOSE) ? "L" : "");
            break;
        case MD_ITEM: snprintf(name, sizeof(name), "%s", (b->flags & MD_TASK) ? ((b->flags & MD_CHECKED) ? "li[x]" : "li[ ]") : "li"); break;
        case MD_TABLE: snprintf(name, sizeof(name), "table%u", b->number); break;
        case MD_ROW: snprintf(name, sizeof(name), (b->flags & MD_HEADER) ? "th" : "tr"); break;
        case MD_CELL: snprintf(name, sizeof(name), "td%s", ALIGN[b->align & 3]); break;
        case MD_RULE: snprintf(name, sizeof(name), "hr"); break;
        default: snprintf(name, sizeof(name), "?"); break;
    }
    put(o, name);
    if (b->kind == MD_PARAGRAPH || b->kind == MD_HEADING || b->kind == MD_CELL) {
        dump_spans(d, b, o);
    } else if (b->kind == MD_CODE) {
        put(o, "\"");
        vec_append(o, md_buf(d, b->text), b->text_len);
        put(o, "\"");
    } else if (b->first_child != MD_NONE && depth < 200) {
        put(o, "{");
        for (u32 c = b->first_child; c != MD_NONE; c = md_block(d, c)->next) {
            if (c != b->first_child) put(o, " ");
            dump_block(d, c, o, depth + 1);
        }
        put(o, "}");
    }
}

static bool md_is(const char* src, const char* want) {
    MdDoc d = {};
    md_parse(&d, src, (u32)strlen(src));
    Vec<char> o = {};
    dump_block(&d, 0, &o, 0);
    vec_push(&o, '\0');
    const bool ok = !strcmp(o.data, want);
    if (!ok) check_failed(__FILE__, __LINE__, "markdown %s\n      got  %s\n      want %s", src, o.data, want);
    vec_free(&o);
    md_free(&d);
    return ok;
}
#define MD(src, want) do { ++g_checks; md_is(src, want); } while (0)

TEST(test_md_blocks, "text: markdown basic blocks") {
    MD("# Title\n\nSome *em* and **strong** and `code`.", "doc{h1\"Title\" p\"Some <E>em</> and <S>strong</> and <C>code</>.\"}");
    MD("## Closed ##\n###### six", "doc{h2\"Closed\" h6\"six\"}");
    MD("####### seven", "doc{p\"####### seven\"}");
    MD("Title\n===\nSub\n---", "doc{h1\"Title\" h2\"Sub\"}");
    MD("---\n***\n_ _ _", "doc{hr hr hr}");
    MD("a\nb\n\nc", "doc{p\"a|SB|b\" p\"c\"}");
    MD("a  \nb\\\nc", "doc{p\"a|HB|b|HB|c\"}");
    MD("    code\n      more\n\n    x\n\ny", "doc{code()\"code\n  more\n\nx\" p\"y\"}");
    MD("<div>hi</div>", "doc{p\"<div>hi</div>\"}");
    MD("", "doc");
}

TEST(test_md_code, "text: markdown fenced code") {
    MD("```py\nx = 1\n```\nafter", "doc{code(py)\"x = 1\" p\"after\"}");
    MD("~~~~ js {1,3}\na\n~~~\nb\n~~~~~", "doc{code(js)\"a\n~~~\nb\"}");
    MD("```cpp\nint x;\n", "doc{code(cpp,open)\"int x;\"}");          // unclosed at the end: still code
    MD("```\n", "doc{code(,open)\"\"}");
    MD("- item\n  ```\n  code\n  ```\n- next", "doc{ul{li{p\"item\" code()\"code\"} li{p\"next\"}}}");
    MD("> ```\n> q\n> ```", "doc{quote{code()\"q\"}}");
    MD("  ```\n  indented\n    more\n  ```", "doc{code()\"indented\n  more\"}");
}

TEST(test_md_lists, "text: markdown nested lists, tasks, loose") {
    MD("- a\n  - b\n    - c\n- d", "doc{ul{li{p\"a\" ul{li{p\"b\" ul{li{p\"c\"}}}}} li{p\"d\"}}}");
    MD("3. x\n4. y", "doc{ol3{li{p\"x\"} li{p\"y\"}}}");
    MD("1) a\n2. b", "doc{ol1{li{p\"a\"}} ol2{li{p\"b\"}}}");
    MD("- a\n+ b", "doc{ul{li{p\"a\"}} ul{li{p\"b\"}}}");
    MD("- a\n\n- b", "doc{ulL{li{p\"a\"} li{p\"b\"}}}");
    MD("- a\n- b\n\nafter", "doc{ul{li{p\"a\"} li{p\"b\"}} p\"after\"}");
    MD("- a\n\n  more\n- b", "doc{ulL{li{p\"a\" p\"more\"} li{p\"b\"}}}");
    MD("- [ ] todo\n- [x] done\n- [y] no", "doc{ul{li[ ]{p\"todo\"} li[x]{p\"done\"} li{p\"[y] no\"}}}");
    MD("para\n2. not a list", "doc{p\"para|SB|2. not a list\"}");     // only "1." interrupts a paragraph
    MD("para\n1. list", "doc{p\"para\" ol1{li{p\"list\"}}}");
    MD("1. a\n\n   b\n\n2. c", "doc{ol1L{li{p\"a\" p\"b\"} li{p\"c\"}}}");
    MD("- > q\n  > r", "doc{ul{li{quote{p\"q|SB|r\"}}}}");
}

TEST(test_md_lazy, "text: markdown lazy continuation and quotes") {
    MD("> a\nb", "doc{quote{p\"a|SB|b\"}}");
    MD("- a\nb", "doc{ul{li{p\"a|SB|b\"}}}");
    MD("> a\n---", "doc{quote{p\"a\"} hr}");
    MD("> a\n\n> b", "doc{quote{p\"a\"} quote{p\"b\"}}");
    MD("> > deep\n> back", "doc{quote{quote{p\"deep|SB|back\"}}}");
    MD(">no space", "doc{quote{p\"no space\"}}");
}

TEST(test_md_tables, "text: markdown GFM tables") {
    MD("| a | b |\n|:--|--:|\n| 1 | 2 |\n| 3 |", "doc{table2{th{td<\"a\" td>\"b\"} tr{td<\"1\" td>\"2\"} tr{td<\"3\" td>\"\"}}}");
    MD("intro\n| a | b |\n|---|:-:|\n| x | y | z |\nafter", "doc{p\"intro\" table2{th{td\"a\" td^\"b\"} tr{td\"x\" td^\"y\"}} p\"after\"}");
    MD("a | b\n--|--\n`c|d` | **e**", "doc{table2{th{td\"a\" td\"b\"} tr{td\"`c\" td\"d`\"}}}");
    MD("| a | b |\n|---|\n", "doc{p\"| a | b ||SB||---|\"}");      // column count mismatch: not a table
    MD("| x \\| y |\n|---|\n| 1 |", "doc{table1{th{td\"x | y\"} tr{td\"1\"}}}");
}

TEST(test_md_inlines, "text: markdown emphasis, links, escapes") {
    MD("**a*", "doc{p\"*<E>a</>\"}");
    MD("*a **b** c*", "doc{p\"<E>a </><ES>b</><E> c</>\"}");
    MD("***x***", "doc{p\"<ES>x</>\"}");
    MD("snake_case_word and a * b * c", "doc{p\"snake_case_word and a * b * c\"}");
    MD("__init__ and _x_", "doc{p\"<S>init</> and <E>x</>\"}");
    MD("~~gone~~ ~one~", "doc{p\"<X>gone</> <X>one</>\"}");
    MD("*unclosed `code*`", "doc{p\"*unclosed <C>code*</>\"}");
    MD("`` a`b `` and `` ` ``", "doc{p\"<C>a`b</> and <C>`</>\"}");
    MD("[t *e*](https://x.y/a_(b) \"title\")", "doc{p\"[t ](https://x.y/a_(b))[<E>e</>](https://x.y/a_(b))\"}");
    MD("<https://a.b/c> <me@x.org>", "doc{p\"[https://a.b/c](https://a.b/c) [me@x.org](mailto:me@x.org)\"}");
    MD("see https://example.com/x. and www.a.org)", "doc{p\"see [https://example.com/x](https://example.com/x). and [www.a.org](https://www.a.org))\"}");
    MD("[a](b", "doc{p\"[a](b\"}");
    MD("[outer [inner](u1)](u2)", "doc{p\"[outer [inner](u1)](u2)\"}");
    MD("![alt](img.png)", "doc{p\"[alt](img.png)\"}");
    MD("\\*not em\\* &amp; &#65; &#x263A; &bogus;", "doc{p\"*not em* & A \xE2\x98\xBA &bogus;\"}");
    MD("a\\b", "doc{p\"a\\b\"}");
    MD("*foo*bar and foo*bar*", "doc{p\"<E>foo</>bar and foo<E>bar</>\"}");
    MD("_foo_bar_ and **a **b** c**", "doc{p\"<E>foo_bar</> and <S>a </><S>b</><S> c</>\"}");
    MD("** not strong **", "doc{p\"** not strong **\"}");
    MD("*multi\nline*", "doc{p\"<E>multi</>|SB|<E>line</>\"}");
    MD("[**bold link**](https://x)", "doc{p\"[<S>bold link</>](https://x)\"}");
    MD("a <b>tag</b> &lt;kept&gt;", "doc{p\"a <b>tag</b> <kept>\"}");
}

TEST(test_md_bounds, "text: markdown nesting bounds and garbage input") {
    // Deep quotes / lists stop nesting at MD_MAX_DEPTH and never crash.
    static char deep[20001];
    for (u32 i = 0; i < 20000; ++i) deep[i] = '>';
    deep[20000] = 0;
    MdDoc d = {};
    CHECK(md_parse(&d, deep, 20000));
    u32 depth = 0;
    for (u32 id = 0; id != MD_NONE && md_block(&d, id)->first_child != MD_NONE; id = md_block(&d, id)->first_child) ++depth;
    CHECKF(depth <= MD_MAX_DEPTH + 1, "depth %u", depth);

    Vec<char> lists = {};
    for (u32 i = 0; i < 2000; ++i) {
        for (u32 k = 0; k < i * 2 && k < 4000; ++k) vec_push(&lists, ' ');
        vec_append(&lists, "- x\n", 4);
    }
    CHECK(md_parse(&d, lists.data, lists.count));
    vec_free(&lists);
    depth = 0;
    for (u32 id = 0; id != MD_NONE && md_block(&d, id)->first_child != MD_NONE; id = md_block(&d, id)->last_child) ++depth;
    CHECKF(depth <= MD_MAX_DEPTH + 2, "list depth %u", depth);

    // Any bytes at all (invalid UTF-8, NUL, CR).
    u32 rs = 777;
    for (u32 round = 0; round < 500; ++round) {
        char raw[300];
        const u32 n = round % sizeof(raw);
        for (u32 i = 0; i < n; ++i) {
            rs = rs * 1103515245u + 12345u;
            raw[i] = (char)(rs >> 16);
        }
        md_parse(&d, raw, n);
        CHECK(d.blocks.count >= 1);
    }

    // Pathological inline input: many delimiters / brackets / backticks.
    Vec<char> p = {};
    for (u32 i = 0; i < 30000; ++i) vec_append(&p, i % 3 ? "*a_" : "[`", i % 3 ? 3 : 2);
    CHECK(md_parse(&d, p.data, p.count));
    vec_free(&p);

    // Random bytes from markdown's alphabet: parse, then check every reference stays in range.
    const char ALPHA[] = "*_~`[]()<>!&#|-+:=\\ \n\t1.xa>h:/w";
    u32 seed = 12345;
    char buf[512];
    for (u32 round = 0; round < 3000; ++round) {
        const u32 n = (seed >> 7) % sizeof(buf);
        for (u32 i = 0; i < n; ++i) {
            seed = seed * 1664525u + 1013904223u;
            buf[i] = ALPHA[(seed >> 16) % (sizeof(ALPHA) - 1)];
        }
        md_parse(&d, buf, n);
        bool ok = d.blocks.count >= 1;
        for (u32 i = 0; i < d.spans.count; ++i) {
            const MdSpan* s = &d.spans.data[i];
            ok = ok && (u64)s->text + s->len <= d.buf.count && s->link <= d.links.count;
        }
        for (u32 i = 0; i < d.blocks.count; ++i) {
            const MdBlock* b = &d.blocks.data[i];
            ok = ok && (u64)b->span_first + b->span_count <= d.spans.count && (u64)b->text + b->text_len <= d.buf.count;
        }
        CHECKF(ok, "round %u", round);
        if (!ok) break;
    }
    md_free(&d);
}

TEST(test_md_speed, "text: markdown reparse of a typical reply is cheap") {
    // ~8 KB reply with every construct; reparsed per streamed chunk, so it must take microseconds, not ms.
    Vec<char> src = {};
    const char* chunk =
        "## Heading\n\nSome **bold**, *em*, `code` and a [link](https://example.com) in a paragraph that wraps over a "
        "few lines of text.\n\n- item one\n  - nested `x`\n- [x] task\n\n| a | b |\n|---|--:|\n| 1 | 2 |\n\n"
        "```cpp\nint main() { return 0; }\n```\n\n> quote with ~~strike~~\n\n";
    while (src.count < 8000) vec_append(&src, chunk, (u32)strlen(chunk));
    MdDoc d = {};
    md_parse(&d, src.data, src.count);
    const f64 t0 = timer_now();
    const u32 rounds = 200;
    for (u32 i = 0; i < rounds; ++i) md_parse(&d, src.data, src.count);
    const f64 us = (timer_now() - t0) * 1e6 / rounds;
    if (g_verbose) printf("      %.1f us per %u-byte parse\n", us, src.count);
    CHECKF(us < 1000.0, "%.1f us per parse", us);
    md_free(&d);
    vec_free(&src);
}

TEST(test_md_reparse, "text: markdown reparse reuses memory") {
    MdDoc d = {};
    const char* text = "# H\n\nSome **text** with a [link](https://x) and\n\n```c\nint x;\n```\n";
    md_parse(&d, text, (u32)strlen(text));
    const u32 blocks = d.blocks.count, spans = d.spans.count;
    const void* data = d.blocks.data;
    for (u32 i = 0; i < 100; ++i) md_parse(&d, text, (u32)strlen(text));
    CHECK(d.blocks.count == blocks && d.spans.count == spans && d.blocks.data == data);
    md_free(&d);
}
