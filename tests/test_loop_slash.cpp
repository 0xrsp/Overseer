// Composer slash commands (app/session_ui_slash): parsing on send and autocomplete. The GUI isn't linked into the
// tests, so the pure file is compiled here.
#include "app/session_ui_slash.cpp"
#include "test.h"

TEST(test_slash_parse, "slash: parse commands, arguments, unknown commands are text") {
    char arg[64];
    CHECK(slash_parse("/compact", arg, sizeof(arg)) == SLASH_COMPACT && !arg[0]);
    CHECK(slash_parse("  /compact   the parser and tests  \n", arg, sizeof(arg)) == SLASH_COMPACT && !strcmp(arg, "the parser and tests"));
    CHECK(slash_parse("/COMPACT x", arg, sizeof(arg)) == SLASH_COMPACT && !strcmp(arg, "x"));
    CHECK(slash_parse("/compact\nmulti\nline", arg, sizeof(arg)) == SLASH_COMPACT && !strcmp(arg, "multi\nline"));
    CHECK(slash_parse("/clear", arg, sizeof(arg)) == SLASH_CLEAR);
    CHECK(slash_parse("/model gpt-6.2", arg, sizeof(arg)) == SLASH_MODEL && !strcmp(arg, "gpt-6.2"));
    CHECK(slash_parse("/effort high", arg, sizeof(arg)) == SLASH_EFFORT && !strcmp(arg, "high"));
    CHECK(slash_parse("/mode auto-edit", arg, sizeof(arg)) == SLASH_MODE && !strcmp(arg, "auto-edit"));
    CHECK(slash_parse("/retry", arg, sizeof(arg)) == SLASH_RETRY);
    CHECK(slash_parse("/rewind", arg, sizeof(arg)) == SLASH_REWIND);
    CHECK(slash_parse("/retry please", arg, sizeof(arg)) == SLASH_RETRY);      // extra words ignored by the runner
    // Not commands: sent as text.
    CHECK(slash_parse("/compactx", arg, sizeof(arg)) == SLASH_NONE);
    CHECK(slash_parse("/usr/bin/env is a path", arg, sizeof(arg)) == SLASH_NONE);
    CHECK(slash_parse("/", arg, sizeof(arg)) == SLASH_NONE);
    CHECK(slash_parse("please /compact", arg, sizeof(arg)) == SLASH_NONE);
    CHECK(slash_parse("", arg, sizeof(arg)) == SLASH_NONE);
    CHECK(slash_parse(nullptr, arg, sizeof(arg)) == SLASH_NONE);
    // Long arguments are cut on a character boundary.
    char small[8];
    CHECK(slash_parse("/compact \xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", small, sizeof(small)) == SLASH_COMPACT);
    CHECKF(!strcmp(small, "\xC3\xA9\xC3\xA9\xC3\xA9"), "%s", small);
    CHECK(slash_info(SLASH_MODEL) && !strcmp(slash_info(SLASH_MODEL)->name, "model"));
    CHECK(!slash_info(SLASH_NONE) && !slash_info(SLASH_COUNT));
}

TEST(test_slash_matches, "slash: autocomplete matches while typing the name") {
    u8 m[SLASH_COUNT];
    CHECK(slash_matches("/", m, SLASH_COUNT) == SLASH_COUNT - 1);
    CHECK(slash_matches("/c", m, SLASH_COUNT) == 2 && m[0] == SLASH_COMPACT && m[1] == SLASH_CLEAR);
    CHECK(slash_matches("/RE", m, SLASH_COUNT) == 2 && m[0] == SLASH_RETRY && m[1] == SLASH_REWIND);
    CHECK(slash_matches("/mo", m, SLASH_COUNT) == 2);
    CHECK(slash_matches("/model", m, SLASH_COUNT) == 1 && m[0] == SLASH_MODEL);
    CHECK(slash_matches("/model ", m, SLASH_COUNT) == 0);       // typing arguments: no popup
    CHECK(slash_matches("/x", m, SLASH_COUNT) == 0);
    CHECK(slash_matches("hello", m, SLASH_COUNT) == 0);
    CHECK(slash_matches("", m, SLASH_COUNT) == 0);
    CHECK(slash_matches("/c", m, 1) == 1);
}
