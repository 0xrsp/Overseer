// Session UI helpers (app/session_ui_fmt). The GUI isn't linked into the tests, so the pure file is compiled here.
#include "app/session_ui_fmt.cpp"
#include "test.h"

TEST(test_sui_relative_time, "session ui: relative time") {
    const u64 now = 1796000000000ull;     // 2026-11
    char b[32];
    sui_relative_time(now, now - 5000, b, sizeof(b));
    CHECKF(!strcmp(b, "just now"), "%s", b);
    sui_relative_time(now, now + 5000, b, sizeof(b));         // clock skew: future times
    CHECKF(!strcmp(b, "just now"), "%s", b);
    sui_relative_time(now, now - 5 * 60000, b, sizeof(b));
    CHECKF(!strcmp(b, "5 min ago"), "%s", b);
    sui_relative_time(now, now - 3ull * 86400000, b, sizeof(b));
    CHECKF(!strcmp(b, "3 d ago"), "%s", b);
    sui_relative_time(now, now - 40ull * 86400000, b, sizeof(b));
    CHECKF(strchr(b, ' ') && !strstr(b, "ago") && strlen(b) <= 6, "%s", b);   // "12 Oct" (same year)
    sui_relative_time(now, now - 400ull * 86400000, b, sizeof(b));
    CHECKF(strstr(b, "2025"), "%s", b);
    sui_relative_time(now, 0, b, sizeof(b));
    CHECK(!b[0]);
    char tiny[4];
    sui_relative_time(now, now - 5 * 60000, tiny, sizeof(tiny));
    CHECK(strlen(tiny) == 3);
}

TEST(test_sui_cost, "session ui: cost") {
    char b[32];
    sui_cost(0, b, sizeof(b));
    CHECK(!b[0]);
    sui_cost(3000, b, sizeof(b));
    CHECKF(!strcmp(b, "<$0.01"), "%s", b);
    sui_cost(420000, b, sizeof(b));
    CHECKF(!strcmp(b, "$0.42"), "%s", b);
    sui_cost(12300000, b, sizeof(b));
    CHECKF(!strcmp(b, "$12.30"), "%s", b);
    sui_cost(1234400000ull, b, sizeof(b));
    CHECKF(!strcmp(b, "$1,234"), "%s", b);
    sui_cost(1234567000000ull, b, sizeof(b));
    CHECKF(!strcmp(b, "$1,234,567"), "%s", b);
    char tiny[5];
    sui_cost(1234567000000ull, tiny, sizeof(tiny));
    CHECK(strlen(tiny) == 4);
}

TEST(test_sui_match, "session ui: title search") {
    CHECK(sui_title_matches("Fix HTTP retries", ""));
    CHECK(sui_title_matches("Fix HTTP retries", nullptr));
    CHECK(sui_title_matches("Fix HTTP retries", "http"));
    CHECK(sui_title_matches("Fix HTTP retries", "RETRIES"));
    CHECK(!sui_title_matches("Fix HTTP retries", "retry"));
    CHECK(!sui_title_matches(nullptr, "x"));
    CHECK(sui_title_matches("Überblick", "\xC3\x9C" "ber"));
}

TEST(test_sui_labels, "session ui: effort / mode labels") {
    u8 e[8];
    const u32 n = sui_effort_items(effort_bit(EFF_LOW) | effort_bit(EFF_HIGH) | effort_bit(EFF_MAX), e);
    CHECK(n == 3 && e[0] == EFF_LOW && e[1] == EFF_HIGH && e[2] == EFF_MAX);
    CHECK(sui_effort_items(0, e) == 0);
    CHECK(!strcmp(sui_effort_label(EFF_XHIGH), "Extra high"));
    CHECK(!strcmp(sui_effort_label(EFF_DEFAULT), "Default"));
    CHECK(!strcmp(sui_mode_label(PERM_AUTO_EDIT), "Auto-edit"));
    CHECK(!strcmp(sui_mode_label(200), "Ask"));
    CHECK(sui_mode_tip(PERM_PLAN)[0] && !sui_mode_tip(99)[0]);
    CHECK(!strcmp(sui_provider_label(PROV_OPENAI), "OpenAI") && !sui_provider_label(99)[0]);
}

static void build_session(Transcript* t) {
    u32 m = tr_add_msg(t, ROLE_USER);
    tr_add_text(t, m, "first");
    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "m");
    tr_add_tool_call(t, m, "c1", "write", "{\"path\":\"src/a.cpp\",\"content\":\"x\"}");
    tr_add_tool_call(t, m, "c2", "read", "{\"path\":\"src/b.cpp\"}");
    m = tr_add_msg(t, ROLE_USER);
    tr_add_tool_result(t, m, "c1", "ok", 2, false);
    m = tr_add_msg(t, ROLE_USER);
    tr_add_text(t, m, "second");
    tr_add_text(t, m, "more");
    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "m");
    tr_add_tool_call(t, m, "c3", "edit", "{\"path\":\"src/c.cpp\"}");
    tr_add_tool_call(t, m, "c4", "edit", "{\"path\":\"src/a.cpp\"}");
    tr_add_tool_call(t, m, "c5", "edit_file", "{\"file_path\":\"src/d.cpp\"}");
    tr_add_tool_call(t, m, "c6", "edit", "not json");
    m = tr_add_msg(t, ROLE_USER);
    tr_add_notice(t, m, "switched");
    // Compaction summary message: notice with COMPACT_MARKER_ID + summary text.
    m = tr_add_msg(t, ROLE_USER);
    if (Part* p = tr_add_part(t, m, PART_NOTICE)) {
        p->text = tr_str(t, "Conversation compacted");
        p->id = tr_str(t, COMPACT_MARKER_ID);
    }
    tr_add_text(t, m, "[Summary of the earlier conversation]\nhello");
}

TEST(test_sui_transcript, "session ui: prompts and rewind files") {
    Transcript t = {};
    build_session(&t);
    CHECK(sui_is_prompt_msg(&t, 0));
    CHECK(!sui_is_prompt_msg(&t, 1));       // assistant
    CHECK(!sui_is_prompt_msg(&t, 2));       // tool results only
    CHECK(sui_is_prompt_msg(&t, 3));
    CHECK(!sui_is_prompt_msg(&t, 5));       // notice only
    CHECK(!sui_is_prompt_msg(&t, 6));       // compaction summary
    CHECK(!sui_is_prompt_msg(&t, 99));
    CHECK(sui_last_prompt(&t) == 3);
    Vec<char> text = {};
    sui_msg_text(&t, 3, &text);
    CHECKF(!strcmp(text.data, "second\n\nmore"), "%s", text.data);
    vec_free(&text);

    Vec<char> files = {};
    u32 n = sui_rewind_files(&t, 0, &files);
    CHECKF(n == 3, "%u", n);                // a (once), c, d; read and bad JSON skipped
    CHECK(files.count && !strcmp(files.data, "src/a.cpp"));
    files.count = 0;
    n = sui_rewind_files(&t, 3, &files);
    CHECKF(n == 3, "%u", n);
    CHECK(!strcmp(files.data, "src/c.cpp"));
    files.count = 0;
    CHECK(sui_rewind_files(&t, 5, &files) == 0);
    vec_free(&files);
    tr_free(&t);
}

TEST(test_sui_json, "session ui: pretty JSON") {
    Vec<char> o = {};
    const char* j = "{\"a\":1,\"b\":[true,null],\"c\":{}}";
    sui_json_pretty(j, (u32)strlen(j), &o);
    vec_push(&o, '\0');
    CHECKF(!strcmp(o.data, "{\n  \"a\": 1,\n  \"b\": [\n    true,\n    null\n  ],\n  \"c\": {}\n}"), "%s", o.data);
    o.count = 0;
    sui_json_pretty("{bad", 4, &o);
    vec_push(&o, '\0');
    CHECK(!strcmp(o.data, "{bad"));
    vec_free(&o);
}
