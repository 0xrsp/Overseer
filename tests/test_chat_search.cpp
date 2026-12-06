// Unit tests for pure chat search (text/chat_search.h): plain / UTF-8 / whole-word matching, markdown inline-span
// joining and block order, live-stream sorting, binary-searched message slices, and match navigation.
#include "test.h"
#include "project/chats.h"
#include "project/paths.h"
#include "project/session_search.h"
#include "text/chat_search.h"
#include "zc/fileio.h"
#include "zc/str.h"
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

TEST(test_chat_search_snippets, "chat_search: single-line UTF-8 snippet windowing, icon stripping, and highlight bounds") {
    char out[220];
    u32 hs = 0, he = 0;

    // Leading PUA icon glyph + spaces stripped while keeping highlight exact.
    const char* att = "\xEE\x9C\xA3  architecture_notes.md";
    chat_search_snippet(att, (u32)strlen(att), 5, 17, out, sizeof(out), &hs, &he);
    CHECK(!strcmp(out, "architecture_notes.md"));
    CHECK(hs == 0 && he == 12 && !memcmp(out + hs, "architecture", 12));

    // Long UTF-8 line gets leading and trailing ellipses without splitting multi-byte scalars.
    const char* long_txt =
        "Preface caf\xC3\xA9 alpha beta gamma delta epsilon zeta eta theta iota "
        "TARGET_TOKEN_HERE "
        "kappa lambda mu nu xi omicron pi rho sigma tau upsilon phi chi psi omega trailing words beyond window end.";
    const char* hit = strstr(long_txt, "TARGET_TOKEN_HERE");
    CHECK(hit != nullptr);
    if (!hit) return;
    const u32 ms = (u32)(hit - long_txt), me = ms + 17;
    chat_search_snippet(long_txt, (u32)strlen(long_txt), ms, me, out, 110, &hs, &he);
    CHECK(!memcmp(out, "\xE2\x80\xA6 ", 4));
    const u32 olen = (u32)strlen(out);
    CHECK(olen >= 3 && !memcmp(out + olen - 3, "\xE2\x80\xA6", 3));
    CHECK(he - hs == 17 && !memcmp(out + hs, "TARGET_TOKEN_HERE", 17));
}

TEST(test_session_search_jsonl_heavy, "session_search: fast JSONL heavy-blob stripping, tool runs, and suggested replies") {
    // Build a transcript with markdown, a 2-call tool run, a document chip, a huge image + opaque blob, and suggested replies.
    Transcript src = {};
    const u32 m0 = tr_add_msg(&src, ROLE_USER, PROV_ANTHROPIC, 1);
    tr_add_text(&src, m0, "Please inspect **needle_target** in the config.");
    {
        Vec<char> big_b64 = {};
        for (u32 i = 0; i < 4000; ++i) vec_append(&big_b64, "QUJDREVGR0hJSktMTU5PUFFSU1RVVldYWVo=", 36);
        vec_push(&big_b64, '\0');
        const u32 mime = tr_str(&src, "image/png");
        const u32 name = tr_str(&src, "needle_target_ignored_thumb.png");
        const u32 data = tr_str(&src, big_b64.data);
        Part* ip = tr_add_part(&src, m0, PART_IMAGE);
        ip->text = mime;
        ip->name = name;
        ip->data = data;
        vec_free(&big_b64);
    }
    {
        const u32 mime = tr_str(&src, "application/pdf");
        const u32 name = tr_str(&src, "spec_needle_target.pdf");
        Part* dp = tr_add_part(&src, m0, PART_DOCUMENT);
        dp->text = mime;
        dp->name = name;
    }

    const u32 m1 = tr_add_msg(&src, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    {
        Vec<char> big_sig = {};
        for (u32 i = 0; i < 2000; ++i) vec_append(&big_sig, "OPAQUE_NEEDLE_TARGET_SIGNATURE_", 31);
        vec_push(&big_sig, '\0');
        const u32 th = tr_str(&src, "internal reasoning");
        const u32 op = tr_str(&src, big_sig.data);
        Part* tp = tr_add_part(&src, m1, PART_THINKING);
        tp->text = th;
        tp->opaque = op;
        vec_free(&big_sig);
    }
    tr_add_tool_call(&src, m1, "c1", "Read", "{\"file_path\":\"src/needle_target.cpp\"}");
    tr_add_tool_call(&src, m1, "c2", "Bash", "{\"command\":\"simpbuild build\"}");
    tr_add_text(&src, m1, "Updated `needle_target` cleanly.\n\n<suggested-replies>\nneedle_target hidden reply\n</suggested-replies>\n");

    SessionHeader hdr = {};
    str_copy(hdr.id, sizeof(hdr.id), "20261206-120000-aa11bb");
    str_copy(hdr.project, sizeof(hdr.project), CHATS_ID);
    str_copy(hdr.title, sizeof(hdr.title), "Refactor needle_target");
    hdr.created_ms = 1000;

    Vec<char> jsonl = {};
    session_write_header(&jsonl, &hdr);
    session_write_msg(&jsonl, &src, 0);
    session_write_msg(&jsonl, &src, 1);
    CHECK(jsonl.count > 200000);    // > 200 KB of base64 + signature
    tr_free(&src);

    SessionSearchScratch sc = {};
    SessionHeader parsed_hdr = {};
    const bool parsed_ok = session_parse_search_jsonl(jsonl.data, jsonl.count, &parsed_hdr, &sc.tr, &sc);
    CHECK(parsed_ok);
    // Stripping heavy "data"/"opaque" blobs keeps the parsed search pool tiny (< 2 KB).
    CHECK(sc.tr.pool.size < 2048);

    SessionSearchResult res = {};
    // Base64 payload content ("QUJDREV") and opaque signature ("OPAQUE_NEEDLE") are never indexed.
    session_search_transcript(&parsed_hdr, "Chats", &sc.tr, nullptr, false, "QUJDREV", 7, false, false, &sc, &res);
    CHECK(res.groups.count == 0);
    session_search_transcript(&parsed_hdr, "Chats", &sc.tr, nullptr, false, "OPAQUE_NEEDLE", 13, false, false, &sc, &res);
    CHECK(res.groups.count == 0);

    // Search for "needle_target": matches user markdown (1), PDF attachment chip (1), Read tool arg summary inside
    // the 2-call run (1), and assistant visible markdown (1) — NOT the image thumb, opaque blob, or <suggested-replies>.
    session_search_transcript(&parsed_hdr, "Chats", &sc.tr, nullptr, false, "needle_target", 13, false, false, &sc, &res);
    CHECK(res.groups.count == 1);
    if (res.groups.count == 1) {
        const SessionHitGroup& g = res.groups.data[0];
        CHECK(g.title_matched);
        CHECK(g.total_matches == 4 && g.hit_count == 4);
        if (g.hit_count == 4) {
            CHECK(res.hits.data[0].kind == SHIT_USER);
            CHECK(res.hits.data[1].kind == SHIT_ATTACHMENT);
            CHECK(res.hits.data[2].kind == SHIT_TOOL && res.hits.data[2].match.sub == CHAT_SUB_SUMMARY);
            CHECK(res.hits.data[3].kind == SHIT_ASSISTANT);
            for (u32 i = 0; i < g.hit_count; ++i) {
                const SessionHit& h = res.hits.data[g.first_hit + i];
                CHECK(h.hl_end - h.hl_start == 13);
                CHECK(!memcmp(h.snippet + h.hl_start, "needle_target", 13));
            }
        }
    }

    session_search_result_free(&res);
    session_search_scratch_free(&sc);
    vec_free(&jsonl);
}

TEST(test_session_search_all_archived, "session_search: multi-project scan, include_archived filter, live open snaps, and cancel") {
    char dir[PATH_CAP];
    test_temp_path8("sess_search_all", dir, sizeof(dir));
    paths_init(dir, nullptr, true);

    // 1. Active session in Chats (older mtime).
    SessionHeader h1 = {};
    str_copy(h1.id, sizeof(h1.id), "20261206-100000-000001");
    str_copy(h1.project, sizeof(h1.project), CHATS_ID);
    str_copy(h1.title, sizeof(h1.title), "Active chat");
    h1.created_ms = 1000;
    CHECK(session_create(&h1));
    {
        Transcript t = {};
        const u32 m = tr_add_msg(&t, ROLE_USER);
        tr_add_text(&t, m, "Investigate quantum_beacon latency");
        CHECK(session_append(&h1, &t, m));
        tr_free(&t);
        char p1[PATH_CAP];
        CHECK(session_path(CHATS_ID, h1.id, p1, sizeof(p1)));
        file_set_mtime_ms(p1, 1700000001000ull);
    }

    // 2. Archived session in project "p1" (middle mtime).
    SessionHeader h2 = {};
    str_copy(h2.id, sizeof(h2.id), "20261206-110000-000002");
    str_copy(h2.project, sizeof(h2.project), "p1");
    str_copy(h2.title, sizeof(h2.title), "Old archived fix");
    h2.created_ms = 2000;
    CHECK(session_create(&h2));
    {
        Transcript t = {};
        const u32 m = tr_add_msg(&t, ROLE_ASSISTANT);
        tr_add_text(&t, m, "Patched `quantum_beacon` in release.");
        CHECK(session_append(&h2, &t, m));
        tr_free(&t);
        char p2[PATH_CAP];
        CHECK(session_path("p1", h2.id, p2, sizeof(p2)));
        file_set_mtime_ms(p2, 1700000005000ull);
        CHECK(session_set_flags("p1", h2.id, SESSION_ARCHIVED));
    }

    // 3. In-memory open session with an active live stream (newest time).
    SessionHeader h3 = {};
    str_copy(h3.id, sizeof(h3.id), "20261206-120000-000003");
    str_copy(h3.project, sizeof(h3.project), "p1");
    str_copy(h3.title, sizeof(h3.title), "Live streaming session");
    h3.created_ms = 1700000009000ull;
    Transcript open_tr = {};
    StreamAccum live = {};
    accum_init(&live);
    {
        StreamEvent ev = {};
        ev.kind = SEV_BLOCK_START;
        ev.part_kind = PART_TEXT;
        ev.index = 0;
        accum_on_event(&live, &ev);
        ev = {};
        ev.kind = SEV_DELTA;
        ev.index = 0;
        ev.text = "Streaming quantum_beacon right now";
        ev.len = (u32)strlen(ev.text);
        accum_on_event(&live, &ev);
    }
    SessionOpenSnap snap;
    session_open_snap_capture(&snap, &h3, &open_tr, &live, true);
    accum_free(&live);
    tr_free(&open_tr);

    SessionProjectDesc projs[2] = {};
    str_copy(projs[0].id, sizeof(projs[0].id), CHATS_ID);
    str_copy(projs[0].name, sizeof(projs[0].name), CHATS_NAME);
    str_copy(projs[1].id, sizeof(projs[1].id), "p1");
    str_copy(projs[1].name, sizeof(projs[1].name), "Engine");

    SessionSearchScratch sc = {};
    SessionSearchResult res = {};
    std::atomic<u64> gen{ 7 };

    SessionSearchOpts opts = {};
    opts.query = "quantum_beacon";
    opts.query_len = 14;
    opts.include_archived = true;   // default ON
    opts.projects = projs;
    opts.project_count = 2;
    opts.open_snaps = &snap;
    opts.open_snap_count = 1;
    opts.cancel_gen = &gen;
    opts.expected_gen = 7;

    CHECK(session_search_all(&opts, &sc, &res));
    CHECK(res.groups.count == 3);
    CHECK(res.total_matches == 3);
    if (res.groups.count == 3) {
        // Newest first: h3 (live) -> h2 (archived) -> h1 (chats).
        CHECK(!strcmp(res.groups.data[0].header.id, h3.id));
        CHECK(res.hits.data[res.groups.data[0].first_hit].match.msg == CHAT_MATCH_LIVE);
        CHECK(!strcmp(res.groups.data[1].header.id, h2.id));
        CHECK((res.groups.data[1].header.flags & SESSION_ARCHIVED) != 0);
        CHECK(!strcmp(res.groups.data[2].header.id, h1.id));
    }

    // Excluding archived drops h2 and keeps h3 + h1.
    opts.include_archived = false;
    CHECK(session_search_all(&opts, &sc, &res));
    CHECK(res.groups.count == 2);
    if (res.groups.count == 2) {
        CHECK(!strcmp(res.groups.data[0].header.id, h3.id));
        CHECK(!strcmp(res.groups.data[1].header.id, h1.id));
    }

    // Stale generation cancels immediately.
    gen.store(8);
    CHECK(!session_search_all(&opts, &sc, &res));

    session_open_snap_free(&snap);
    session_search_result_free(&res);
    session_search_scratch_free(&sc);
}
