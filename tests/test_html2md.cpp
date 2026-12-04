// html2md: tokenizer, entities, URL resolution, conversion of snippets and fixtures (tests/data/html).
#include "core/vec.h"
#include "test.h"
#include "text/html2md.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Vec<char> s_md;

static const char* md(const char* html, const char* base = nullptr, bool whole = false) {
    Html2MdOpts o = {};
    o.base_url = base;
    o.whole_page = whole;
    CHECK(html_to_markdown(html, (u32)strlen(html), &o, &s_md));
    return s_md.data ? s_md.data : "";
}

static const char* md_file(const char* name, const char* base) {
    char path[1024];
    test_data_path(name, path, sizeof(path));
    u32 len = 0;
    char* html = test_read_file(path, &len);
    CHECKF(html != nullptr, "missing fixture %s", name);
    if (!html) return "";
    Html2MdOpts o = {};
    o.base_url = base;
    CHECK(html_to_markdown(html, len, &o, &s_md));
    free(html);
    if (g_verbose) printf("---- %s ----\n%s\n----\n", name, s_md.data);
    return s_md.data ? s_md.data : "";
}

#define CHECK_MD(html, want)                                                        \
    do {                                                                            \
        const char* got_ = md(html);                                                \
        CHECKF(!strcmp(got_, want), "html2md(%s)\n  got:  [%s]\n  want: [%s]", html, got_, want); \
    } while (0)

#define CHECK_HAS(text, s) CHECKF(strstr(text, s) != nullptr, "missing [%s] in:\n%s", s, text)
#define CHECK_NOT(text, s) CHECKF(strstr(text, s) == nullptr, "unexpected [%s] in:\n%s", s, text)

static const char* resolve(const char* base, const char* ref) {
    static Vec<char> v;
    v.count = 0;
    html_resolve_url(base, ref, (u32)strlen(ref), &v);
    vec_push(&v, '\0');
    return v.data;
}

TEST(test_html_lex, "html2md: tokenizer") {
    const char* src = "<a HREF='x y' data-v=1 checked>t&amp;</A ><!-- c --><br/><x =oops>";
    HtmlLexer lx;
    html_lex_init(&lx, src, (u32)strlen(src));
    HtmlTok t;
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_START && html_name_is(t.text, t.len, "a") && t.attr_count == 3);
    u32 n = 0;
    const char* v = html_attr(&t, "href", &n);
    CHECK(v && n == 3 && !memcmp(v, "x y", 3));
    CHECK(html_attr(&t, "data-v", &n) && n == 1);
    CHECK(html_attr(&t, "checked", &n) && n == 0);
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_TEXT && t.len == 6);
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_END && html_name_is(t.text, t.len, "a"));
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_START && t.self_closing && html_name_is(t.text, t.len, "br"));
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_START && t.attr_count == 1);
    CHECK(!html_lex_next(&lx, &t) && t.kind == HTOK_EOF);

    // Raw text: script content up to its own end tag only; unterminated constructs end at EOF.
    const char* raw = "<script>if (a<b) x = '</p>';</script >after<!-- open";
    html_lex_init(&lx, raw, (u32)strlen(raw));
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_START);
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_TEXT && t.literal && t.len == 20);
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_END);
    CHECK(html_lex_next(&lx, &t) && t.kind == HTOK_TEXT && t.len == 5);
    CHECK(!html_lex_next(&lx, &t));
    const char* cut[] = { "<", "<a", "<a href=\"x", "</", "<!", "<![CDATA[x", "<script>never closed", "&#x" };
    for (const char* s : cut) {
        html_lex_init(&lx, s, (u32)strlen(s));
        u32 guard = 0;
        while (html_lex_next(&lx, &t) && ++guard < 100) {}
        CHECKF(guard < 100, "lexer loops on %s", s);
        md(s);
    }
}

TEST(test_html_url, "html2md: URL resolution") {
    const char* b = "https://ex.com/a/b/page.html?q=1#f";
    CHECK(!strcmp(resolve(b, "x.html"), "https://ex.com/a/b/x.html"));
    CHECK(!strcmp(resolve(b, "../c/./d.html"), "https://ex.com/a/c/d.html"));
    CHECK(!strcmp(resolve(b, "../../../../up"), "https://ex.com/up"));
    CHECK(!strcmp(resolve(b, "/root?z=2#k"), "https://ex.com/root?z=2#k"));
    CHECK(!strcmp(resolve(b, "//cdn.ex.com/s.js"), "https://cdn.ex.com/s.js"));
    CHECK(!strcmp(resolve(b, "?p=2"), "https://ex.com/a/b/page.html?p=2"));
    CHECK(!strcmp(resolve(b, "#sec"), "https://ex.com/a/b/page.html?q=1#sec"));
    CHECK(!strcmp(resolve(b, "mailto:a@b.c"), "mailto:a@b.c"));
    CHECK(!strcmp(resolve(b, "  sub/ "), "https://ex.com/a/b/sub/"));
    CHECK(!strcmp(resolve("https://ex.com", "p"), "https://ex.com/p"));
    CHECK(!strcmp(resolve(nullptr, "rel/x"), "rel/x"));
    CHECK(!strcmp(resolve("not a url", "rel/x"), "rel/x"));
}

TEST(test_html2md_snippets, "html2md: snippets") {
    CHECK_MD("<p>Hello   <b>bold</b>\n world</p><p>Two</p>", "Hello **bold** world\n\nTwo");
    CHECK_MD("<p><b> spaced </b>x<i></i>y</p>", "**spaced** xy");
    CHECK_MD("<h2>Title <code>x</code></h2>text", "## Title `x`\n\ntext");
    CHECK_MD("<h3></h3><p>after empty heading</p>", "after empty heading");
    CHECK_MD("a<br>b<br><br>c", "a\nb\n\nc");
    CHECK_MD("<ul><li>a<ul><li>b</li></ul></li><li>c</li></ul>", "- a\n  - b\n- c");
    CHECK_MD("<ol><li>a<ol><li>b</li></ol></li></ol>", "1. a\n   1. b");
    CHECK_MD("<blockquote><p>q1</p><p>q2</p></blockquote><p>out</p>", "> q1\n>\n> q2\n\nout");
    CHECK_MD("<p>x <a href='https://a.b/c d(1)'>link <b>t</b></a> y</p>", "x [link **t**](https://a.b/c%20d%281%29) y");
    CHECK_MD("<a href='/x'><div>card</div><p>text</p></a>", "[card text](/x)");
    CHECK_MD("<code>a``b</code> <code>`x`</code>", "```a``b``` `` `x` ``");
    CHECK_MD("<pre>a\n\n  b</pre>", "```\na\n\n  b\n```");
    CHECK_MD("<pre><code class='lang-py'>x = ```\n</code></pre>", "````py\nx = ```\n````");
    CHECK_MD("<table><tr><th>a</th><th>b</th></tr><tr><td>1</td><td>2|3</td></tr></table>", "| a | b |\n| --- | --- |\n| 1 | 2\\|3 |");
    CHECK_MD("<table><tr><td>a<table><tr><td>in1</td><td>in2</td></tr></table></td><td>b</td></tr><tr><td>c</td><td>d</td></tr></table>",
             "| a in1 in2 | b |\n| --- | --- |\n| c | d |");
    CHECK_MD("<li>stray item</li>", "- stray item");
    CHECK_MD("<p>a<hr>b</p>", "a\n\n---\n\nb");
    CHECK_MD("<dl><dt>Term</dt><dd>Def</dd></dl>", "**Term**\n: Def");
    CHECK_MD("<ul><li><p>p1</p><pre>code</pre></li></ul>", "- p1\n  ```\n  code\n  ```");
    CHECK_MD("<blockquote><ul><li>x</li></ul></blockquote>", "> - x");
    CHECK_MD("", "");
    CHECK_MD("   \n ", "");
}

TEST(test_html2md_scope, "html2md: main / article scope and dropped parts") {
    const char* page = "<title>T</title><nav>menu</nav><p>outside</p><main><p>inside</p></main><p>after</p>";
    CHECK(!strcmp(md(page), "# T\n\ninside"));
    CHECK(!strcmp(md(page, nullptr, true), "# T\n\noutside\n\ninside\n\nafter"));
    CHECK(!strcmp(md("<p>x</p><article>a1</article><article>a2</article>"), "x\n\na1\n\na2"));
    CHECK(!strcmp(md("<p>x</p><div role=main>m</div>"), "m"));
    // Without a </head>, body content still shows up.
    CHECK(!strcmp(md("<html><head><title>Hi</title><meta x><p>body text"), "# Hi\n\nbody text"));
}

TEST(test_html2md_fixtures, "html2md: fixtures") {
    const char* a = md_file("html/article.html", "https://blog.example.com/posts/2026/ring.html");
    CHECK(!strncmp(a, "# Understanding Ring Buffers\n\n", 30));
    CHECK_HAS(a, "A *ring buffer* is a fixed-size queue that **wraps around**. It is used in audio, networking and logging.");
    CHECK_HAS(a, "## Why use one?\n");
    CHECK_NOT(a, "¶");
    CHECK_HAS(a, "[the queue docs](https://blog.example.com/posts/docs/queues.html)");
    CHECK_HAS(a, "[this paper](https://example.org/x?a=1&b=2).\nNew line after a break.");
    CHECK_HAS(a, "- Constant memory\n- No allocation\n  - Nested `push`\n  - Nested two\n- Cache friendly");
    CHECK_HAS(a, "3. Third\n4. Fourth");
    CHECK_HAS(a, "> Simple things should be simple.\n>\n> Second quote paragraph.");
    CHECK_HAS(a, "![A ring buffer](https://blog.example.com/posts/2026/img/ring.png)");
    CHECK_HAS(a, "\n---\n");
    CHECK_HAS(a, "By [Sam](https://blog.example.com/authors/sam)");
    CHECK_NOT(a, "pixel.gif");
    CHECK_NOT(a, "tracking");
    CHECK_NOT(a, "color: red");
    CHECK_NOT(a, "Home");
    CHECK_NOT(a, "newsletter");     // outside the article
    CHECK_NOT(a, "footer");
    CHECK_NOT(a, "Related posts");

    const char* d = md_file("html/docs.html", "https://docs.example.com/other/");
    CHECK(!strncmp(d, "# vecs - API docs\n\n# Vec API\n\n", 30));
    CHECK_HAS(d, "Use `vec_push` to append. Literal backticks: ``a`b``.");
    CHECK_HAS(d, "```cpp\ntemplate <class T> bool vec_push(Vec<T>* v, const T& x) {\n    if (v->count == v->cap) grow(v);\n\n"
                 "    return true;   // keep   spacing\n}\n```");
    CHECK_HAS(d, "```\nplain pre\n  indented\n```");
    CHECK_HAS(d, "Function list\n\n| Name | Returns | Notes |\n| --- | --- | --- |\n| `vec_push` | bool | false when **out of memory** |");
    CHECK_HAS(d, "| [vec_free](https://docs.example.com/api/v2/vec_free.html) | void | a \\| b |");
    CHECK_HAS(d, "| spans two |  | last |");
    CHECK_HAS(d, "| short row |  |  |");
    CHECK_HAS(d, "Layout cell one\n\nLayout cell two");
    CHECK_HAS(d, "**Capacity**\n: Number of slots.");
    CHECK_HAS(d, "![diagram](https://docs.example.com/api/img/diagram.svg)");
    CHECK_NOT(d, "data:image");
    static const char* const gone[] = { "hidden text", "display none text", "aria hidden", "Copy", "svg title", "svg text", "template text",
                                        "enable js", "footer text", "Index" };
    for (const char* g : gone) CHECK_NOT(d, g);

    const char* s = md_file("html/soup.html", "http://127.0.0.1:8080/dir/page");
    CHECK_HAS(s, "First para **bold *both*** after");
    CHECK_HAS(s, "[unquoted link](http://127.0.0.1:8080/dir/foo.html)");
    CHECK_NOT(s, "a comment");
    CHECK_HAS(s, "Div after unclosed p");
    CHECK_HAS(s, "- one\n- two\n- three");
    CHECK_HAS(s, "| a | b |\n| --- | --- |\n| c | d |");
    CHECK_HAS(s, "a < b and c > d, AT&T, 5 < 6 &unknown; \xEF\xBF\xBD \xEF\xBF\xBD \xEF\xBF\xBD");
    CHECK_HAS(s, "CDATA: <raw> & stuff");
    CHECK_HAS(s, "Weird custom <");
    CHECK_HAS(s, "double lt");
    CHECK_HAS(s, "Stray end tags\n\ncontinue");     // </div> closes the div still open from above
    CHECK_NOT(s, "document.write");
    CHECK_HAS(s, "Tail js link Back to top empty href");
    CHECK_HAS(s, "```\nunclosed pre at the end\n  with tags\n```");

    const char* e = md_file("html/entities.html", nullptr);
    CHECK_HAS(e, "& < > \" ' \xC2\xA9 \xC2\xAE \xE2\x84\xA2 \xE2\x80\xA6 \xE2\x80\x94 \xE2\x80\x93 \xE2\x82\xAC \xC3\xA9\xC3\x89 \xCE\xB1\xCF\x89 x");
    CHECK_HAS(e, "ABC \xF0\x9F\x98\x80 \xF0\x9F\x98\x80 & \xC2\xA9" "2 &notanentity; &#; &#x; &AMP;");
    CHECK_HAS(e, "caf\xC3\xA9 na\xC3\xAFve \xE2\x86\x90\xE2\x86\x92 \xE2\x89\xA4\xE2\x89\xA5");
}

TEST(test_html2md_fuzz, "html2md: random tag soup never breaks") {
    static const char* const parts[] = {
        "<p>", "</p>", "<b>", "</b>", "<i>", "</i>", "<a href='x'>", "<a href=#y>", "</a>", "<ul>", "</ul>", "<ol>",
        "</ol>", "<li>", "</li>", "<table>", "</table>", "<tr>", "<td>", "</td>", "<th colspan=3>", "<pre>", "</pre>",
        "<code>", "</code>", "<blockquote>", "</blockquote>", "<h2>", "</h2>", "<br>", "<hr>", "<img src=i.png alt=a>",
        "<script>", "</script>", "<!--", "-->", "<![CDATA[", "]]>", "&amp;", "&#x41;", "&", "<", ">", " ", "\n", "text",
        "`", "|", "<main>", "</main>", "<div hidden>", "</div>", "<caption>", "<dl><dt>", "<dd>", "<head>", "<title>",
        "</title>", "<svg>", "</svg>", "\xC3\xA9", "\xFF", "<x y=\"", "'", "\"",
    };
    u32 seed = 12345;
    Vec<char> html = {};
    Html2MdOpts o = {};
    o.base_url = "https://ex.com/a/";
    for (u32 iter = 0; iter < 3000; ++iter) {
        html.count = 0;
        const u32 n = 1 + iter % 60;
        for (u32 k = 0; k < n; ++k) {
            seed = seed * 1103515245u + 12345u;
            const char* p = parts[(seed >> 8) % ARRAY_COUNT(parts)];
            vec_append(&html, p, (u32)strlen(p));
        }
        o.whole_page = iter & 1;
        o.max_out = iter % 7 == 0 ? 64 : 0;
        const bool ok = html_to_markdown(html.data, html.count, &o, &s_md);
        CHECK(ok && s_md.data && s_md.data[s_md.count] == 0 && strlen(s_md.data) == s_md.count);
    }
    vec_free(&html);
}

TEST(test_html2md_bounds, "html2md: depth, size and output cap") {
    // 100 000 nested divs / spans / lists: bounded stack, no crash, text survives.
    Vec<char> big = {};
    for (u32 i = 0; i < 50000; ++i) vec_append(&big, "<ul><li><b>", 11);
    vec_append(&big, "deep", 4);
    vec_push(&big, '\0');
    Html2MdOpts o = {};
    CHECK(html_to_markdown(big.data, big.count - 1, &o, &s_md));
    CHECK(strstr(s_md.data, "deep") != nullptr);
    // Output cap: cut at a line boundary with a note.
    big.count = 0;
    for (u32 i = 0; i < 2000; ++i) vec_append(&big, "<p>paragraph text here</p>", 26);
    o.max_out = 1000;
    CHECK(html_to_markdown(big.data, big.count, &o, &s_md));
    CHECK(s_md.count < 1100 && strstr(s_md.data, "[... output truncated]"));
    vec_free(&big);
    vec_free(&s_md);
}
