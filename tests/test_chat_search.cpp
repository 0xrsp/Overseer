// Unit tests for pure chat search (text/chat_search.h): plain / UTF-8 / whole-word matching, markdown inline-span
// joining and block order, live-stream sorting, binary-searched message slices, and match navigation.
#include "test.h"
#include "text/chat_search.h"
#include <string.h>

namespace {

void run_text(const char* text, const char* query, bool cs, bool ww, Vec<ChatMatch>* out,
              u32 msg = 0, u32 part = 0, u8 sub = CHAT_SUB_MAIN, u32 block = 0) {
    out->count = 0;
    chat_search_text(text, (u32)strlen(text), query, (u32)strlen(query), cs, ww, msg, part, sub, block, out);
}

void run_md(const char* md, const char* query, bool cs, bool ww, Vec<ChatMatch>* out, u32 msg = 0, u32 part = 0) {
    MdDoc doc = {};
    Vec<char> scratch = {};
    out->count = 0;
    md_parse(&doc, md, (u32)strlen(md));
    chat_search_md(&doc, query, (u32)strlen(query), cs, ww, msg, part, &scratch, out);
    vec_free(&scratch);
    md_free(&doc);
}

}  // namespace

TEST(test_chat_search_plain, "chat_search: case sensitivity, whole word, and non-overlapping spans") {
    Vec<ChatMatch> m = {};

    // Case-insensitive vs case-sensitive.
    run_text("Cat scatter CAT cat_1 cat", "cat", false, false, &m);
    CHECK(m.count == 5);
    CHECK(m.data[0].start == 0 && m.data[0].end == 3);
    CHECK(m.data[1].start == 5 && m.data[1].end == 8);

    run_text("Cat scatter CAT cat_1 cat", "cat", true, false, &m);
    CHECK(m.count == 3);
    CHECK(m.data[0].start == 5 && m.data[1].start == 16 && m.data[2].start == 22);

    // Whole-word excludes "scatter" and "cat_1".
    run_text("Cat scatter CAT cat_1 cat!", "cat", false, true, &m);
    CHECK(m.count == 3);
    CHECK(m.data[0].start == 0 && m.data[1].start == 12 && m.data[2].start == 22);

    // Query ending in punctuation still checks word boundary on the identifier side only.
    run_text("my_http_send(x); http_send(y);", "http_send(", true, true, &m);
    CHECK(m.count == 1);
    CHECK(m.data[0].start == 17 && m.data[0].end == 27);

    // Non-overlapping advancement and empty / oversized queries.
    run_text("aaaaa", "aa", true, false, &m);
    CHECK(m.count == 2);
    CHECK(m.data[0].start == 0 && m.data[0].end == 2);
    CHECK(m.data[1].start == 2 && m.data[1].end == 4);

    m.count = 0;
    chat_search_text("hello", 5, "", 0, false, false, 0, 0, 0, 0, &m);
    CHECK(m.count == 0);
    run_text("hi", "longer_query", false, false, &m);
    CHECK(m.count == 0);

    vec_free(&m);
}

TEST(test_chat_search_utf8, "chat_search: UTF-8 folding and malformed byte safety") {
    Vec<ChatMatch> m = {};

    // Latin-1 UTF-8 case folding ("café" = 5 bytes: c a f C3 A9; "CAFÉ" = C A F C3 89).
    const char* txt = "un caf\xC3\xA9, deux CAF\xC3\x89S, trois Caf\xC3\xA9!";
    run_text(txt, "caf\xC3\xA9", false, false, &m);
    CHECK(m.count == 3);
    CHECK(m.data[0].start == 3 && m.data[0].end == 8);

    // Whole-word UTF-8 excludes "CAFÉS".
    run_text(txt, "CAF\xC3\x89", false, true, &m);
    CHECK(m.count == 2);
    CHECK(m.data[0].start == 3 && m.data[0].end == 8);
    CHECK(m.data[1].start == 29 && m.data[1].end == 34);

    // Case-sensitive UTF-8.
    run_text(txt, "Caf\xC3\xA9", true, false, &m);
    CHECK(m.count == 1 && m.data[0].start == 29 && m.data[0].end == 34);

    // Malformed UTF-8 bytes in untrusted input never hang or falsely match valid scalars.
    const char bad[] = { 'a', (char)0xC3, 'b', 'c', 'a', 'f', (char)0xC3, (char)0xA9, 0 };
    m.count = 0;
    chat_search_text(bad, (u32)strlen(bad), "caf\xC3\xA9", 5, false, false, 0, 0, 0, 0, &m);
    CHECK(m.count == 1 && m.data[0].start == 3 && m.data[0].end == 8);

    vec_free(&m);
}

TEST(test_chat_search_markdown, "chat_search: spans across inline formatting, soft breaks, tables, and code") {
    Vec<ChatMatch> m = {};

    const char* md =
        "## Retry Overview\n\n"
        "`http_send` now retries **transient** failures across\n"
        "soft-wrapped lines.\n\n"
        "> Quoted *retry* note\n\n"
        "- first `retry` item\n"
        "- second item\n\n"
        "| Field | Description |\n"
        "|---|---|\n"
        "| `max_retries` | retry cap |\n\n"
        "```cpp\n"
        "// retry loop\n"
        "retry_once();\n"
        "```\n";

    // Phrases crossing inline code, bold, and soft line breaks match at exact logical block offsets.
    run_md(md, "http_send now retries transient failures across soft-wrapped", false, false, &m);
    CHECK(m.count == 1);
    CHECK(m.data[0].start == 0 && m.data[0].end == 60);

    // Top-to-bottom block traversal order: heading -> paragraph -> blockquote -> list -> table cells -> code block.
    run_md(md, "retry", false, false, &m);
    CHECK(m.count == 6);
    for (u32 i = 1; i < m.count; ++i) CHECK(chat_match_cmp(m.data[i - 1], m.data[i]) < 0);

    // Code block byte offsets match md_buf(doc, b->text) directly.
    const ChatMatch last = m.data[m.count - 1];
    CHECK(last.start == 14 && last.end == 19);

    vec_free(&m);
}

TEST(test_chat_search_navigation, "chat_search: message range lookup, live ordering, and wrap-around stepping") {
    Vec<ChatMatch> m = {};
    run_text("alpha one", "alpha", false, false, &m, 0, 0);
    chat_search_text("alpha two alpha three", 21, "alpha", 5, false, false, 2, 1, CHAT_SUB_MAIN, 0, &m);
    chat_search_text("streaming alpha", 15, "alpha", 5, false, false, CHAT_MATCH_LIVE, 0, CHAT_SUB_MAIN, 0, &m);
    CHECK(m.count == 4);

    // Message range binary search (including missing messages and CHAT_MATCH_LIVE at the tail).
    u32 f = 0, e = 0;
    chat_match_msg_range(m.data, m.count, 0, &f, &e);
    CHECK(f == 0 && e == 1);
    chat_match_msg_range(m.data, m.count, 1, &f, &e);
    CHECK(f == 1 && e == 1);
    chat_match_msg_range(m.data, m.count, 2, &f, &e);
    CHECK(f == 1 && e == 3);
    chat_match_msg_range(m.data, m.count, CHAT_MATCH_LIVE, &f, &e);
    CHECK(f == 3 && e == 4);

    // Anchor selection picks the first match at or after the viewport / previous anchor and wraps to 0 past the end.
    ChatMatch anchor = {};
    anchor.msg = 1;
    CHECK(chat_search_pick_from(m.data, m.count, anchor) == 1);
    anchor.msg = CHAT_MATCH_LIVE;
    anchor.part = 5;
    CHECK(chat_search_pick_from(m.data, m.count, anchor) == 0);

    // Forward / backward wrap-around stepping.
    CHECK(chat_search_step(0, -1, true) == -1);
    CHECK(chat_search_step(4, -1, true) == 0);
    CHECK(chat_search_step(4, -1, false) == 3);
    CHECK(chat_search_step(4, 3, true) == 0);
    CHECK(chat_search_step(4, 0, false) == 3);
    CHECK(chat_search_step(4, 1, true) == 2);

    vec_free(&m);
}
