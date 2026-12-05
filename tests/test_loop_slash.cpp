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
    CHECK(slash_parse("/watch 12", arg, sizeof(arg)) == SLASH_WATCH && !strcmp(arg, "12"));
    CHECK(slash_parse("/fix pr 12", arg, sizeof(arg)) == SLASH_FIX && !strcmp(arg, "pr 12"));
    CHECK(slash_parse("/review pr 42 focus on security", arg, sizeof(arg)) == SLASH_REVIEW && !strcmp(arg, "pr 42 focus on security"));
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
    CHECK(slash_matches("/RE", m, SLASH_COUNT) == 3 && m[0] == SLASH_RETRY && m[1] == SLASH_REWIND && m[2] == SLASH_REVIEW);
    CHECK(slash_matches("/rev", m, SLASH_COUNT) == 1 && m[0] == SLASH_REVIEW);
    CHECK(slash_matches("/f", m, SLASH_COUNT) == 1 && m[0] == SLASH_FIX);
    CHECK(slash_matches("/mo", m, SLASH_COUNT) == 2);
    CHECK(slash_matches("/model", m, SLASH_COUNT) == 1 && m[0] == SLASH_MODEL);
    CHECK(slash_matches("/model ", m, SLASH_COUNT) == 0);       // typing arguments: no popup
    CHECK(slash_matches("/x", m, SLASH_COUNT) == 0);
    CHECK(slash_matches("hello", m, SLASH_COUNT) == 0);
    CHECK(slash_matches("", m, SLASH_COUNT) == 0);
    CHECK(slash_matches("/c", m, 1) == 1);
}

TEST(test_slash_arg_typing, "slash: the argument being typed") {
    u8 cmd = 0;
    const char* partial = nullptr;
    CHECK(slash_arg_typing("/effort h", &cmd, &partial) && cmd == SLASH_EFFORT && !strcmp(partial, "h"));
    CHECK(slash_arg_typing("/MODEL   ", &cmd, &partial) && cmd == SLASH_MODEL && !partial[0]);
    CHECK(slash_arg_typing("/account Work Max", &cmd, &partial) && cmd == SLASH_ACCOUNT && !strcmp(partial, "Work Max"));
    CHECK(!slash_arg_typing("/effort", &cmd, &partial));            // still the name
    CHECK(!slash_arg_typing("/clear x", &cmd, &partial));           // no arguments
    CHECK(!slash_arg_typing("/nope x", &cmd, &partial));
    CHECK(!slash_arg_typing("/compact a\nb", &cmd, &partial));      // a second line: not a value any more
    CHECK(!slash_arg_typing("effort h", &cmd, &partial));
    CHECK(!slash_arg_typing(nullptr, &cmd, &partial));
}

static SlashArg arg(const char* value, const char* label) {
    SlashArg a = {};
    strcpy(a.value, value);
    strcpy(a.label, label);
    return a;
}

TEST(test_slash_arg_match, "slash: argument values by prefix, word and exact match") {
    const SlashArg models[] = {
        arg("claude-opus-5-5", "Opus 5.5"),
        arg("claude-sonnet-5-5", "Sonnet 5.5"),
        arg("claude-haiku-5-5", "Haiku 5.5"),
        arg("gpt-5", "GPT-5"),
        arg("gpt-5-mini", "GPT-5 mini"),
    };
    const u32 n = sizeof(models) / sizeof(models[0]);
    CHECK(slash_arg_score("", &models[0]) == 2);
    CHECK(slash_arg_score("OPUS", &models[0]) == 2);                // label prefix
    CHECK(slash_arg_score("claude-op", &models[0]) == 2);           // value prefix
    CHECK(slash_arg_score("opus-5", &models[0]) == 1);              // a word inside the value
    CHECK(slash_arg_score("pus", &models[0]) == 0);
    CHECK(slash_arg_score("gpt-5", &models[3]) == 3);
    CHECK(slash_arg_score("gpt-5 ", &models[3]) == 3);              // trailing space ignored
    u32 order[8];
    CHECK(slash_arg_filter("", models, n, order) == n && order[0] == 0 && order[4] == 4);
    CHECK(slash_arg_filter("5.5", models, n, order) == 3);
    // Best first: the exact gpt-5 before its longer sibling, prefixes before word matches.
    CHECK(slash_arg_filter("gpt-5", models, n, order) == 2 && order[0] == 3 && order[1] == 4);
    CHECK(slash_arg_filter("mini", models, n, order) == 1 && order[0] == 4);
    CHECK(slash_arg_filter("x", models, n, order) == 0);
    u32 fits = 0;
    CHECK(slash_arg_pick("opus", models, n, &fits) == 0 && fits == 1);
    CHECK(slash_arg_pick("Sonnet 5.5", models, n, &fits) == 1);
    CHECK(slash_arg_pick("gpt-5", models, n, &fits) == 3 && fits == 2);     // exact wins over the prefix
    CHECK(slash_arg_pick("claude", models, n, &fits) == -1 && fits == 3);   // ambiguous
    CHECK(slash_arg_pick("x", models, n, &fits) == -1 && fits == 0);
    CHECK(slash_arg_pick("", models, n, &fits) == -1);
    const SlashArg efforts[] = { arg("low", "Low"), arg("medium", "Medium"), arg("high", "High"), arg("xhigh", "Extra high") };
    CHECK(slash_arg_pick("h", efforts, 4, nullptr) == 2);                   // a prefix beats a word match
    CHECK(slash_arg_pick("extra", efforts, 4, nullptr) == 3);
    CHECK(slash_arg_pick("HIGH", efforts, 4, nullptr) == 2);
}
