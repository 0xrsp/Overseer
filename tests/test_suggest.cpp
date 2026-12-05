// Suggested replies: the trailing <suggested-replies> block (text/suggest.h) and its rule in the prompts.
#include "zc/str.h"
#include "test.h"
#include "text/suggest.h"
#include <stdio.h>
#include <string.h>

static u32 visible(const char* s, bool streaming = false) { return suggest_visible_len(s, (u32)strlen(s), streaming); }

static void parse(const char* s, u32 want, const char* const* items) {
    Suggestions out;
    const bool ok = suggest_parse(s, (u32)strlen(s), &out);
    CHECKF(ok == (want > 0) && out.count == want, "[%s]: %u replies, want %u", s, out.count, want);
    for (u32 i = 0; i < want && i < out.count; ++i) CHECKF(!strcmp(out.items[i], items[i]), "[%s] -> [%s], want [%s]", s, out.items[i], items[i]);
}

TEST(test_suggest_visible, "suggest: block hidden from the shown text") {
    CHECK(visible("") == 0);
    CHECK(visible("Plain answer.") == 13);
    const char* a = "Done. Merge it?\n\n<suggested-replies>\nYes\nNo\n</suggested-replies>\n";
    CHECK(visible(a) == 15);
    CHECK(visible("Merge?\n  <suggested-replies>\nYes\n</suggested-replies>  \n\n") == 6);
    CHECK(visible("<suggested-replies>\nYes\n</suggested-replies>") == 0);
    // Unclosed (still streaming or cut off): hidden to the end.
    CHECK(visible("Merge?\n<suggested-replies>\nYe", true) == 6);
    CHECK(visible("Merge?\n<suggested-replies>\nYe", false) == 6);
    // Text after the block, or the tag mid-line: not a block.
    const char* b = "Use <suggested-replies> to add buttons.";
    CHECK(visible(b) == strlen(b));
    const char* c = "Example:\n<suggested-replies>\nYes\n</suggested-replies>\nThat's the format.";
    CHECK(visible(c) == strlen(c));
    // An earlier example doesn't hide anything; only the trailing block counts.
    const char* d = "x\n<suggested-replies>\nA\n</suggested-replies>\nmore\n<suggested-replies>\nB\n</suggested-replies>";
    CHECK(visible(d) == (u32)(strstr(d, "more") - d) + 4);
    // An opening tag still arriving is hidden only while streaming.
    CHECK(visible("Merge?\n<sugg", true) == 6);
    CHECK(visible("Merge?\n<sugg", false) == 12);
    CHECK(visible("a < b\n<", true) == 5);
    CHECK(visible("a\n<sugar", true) == 8);
}

TEST(test_suggest_parse, "suggest: replies from the block") {
    const char* yn[] = { "Yes", "No" };
    parse("Merge?\n<suggested-replies>\nYes\nNo\n</suggested-replies>", 2, yn);
    parse("Merge?\r\n<suggested-replies>\r\n- Yes\r\n\r\n* No\r\n</suggested-replies>\r\n", 2, yn);
    parse("Merge?\n<suggested-replies>\n1. \"Yes\"\n2) \xE2\x80\x9CNo\xE2\x80\x9D\n</suggested-replies>", 2, yn);
    parse("Merge?\n<suggested-replies>\n\xE2\x80\xA2 Yes\n  No  \nYes\n</suggested-replies>", 2, yn);     // duplicate dropped
    parse("<suggested-replies>Yes\nNo</suggested-replies>", 2, yn);
    const char* one[] = { "Merge into dev" };
    parse("x\n<suggested-replies>\nMerge into dev", 1, one);       // unclosed
    parse("x\n<suggested-replies>\n\n</suggested-replies>", 0, nullptr);
    parse("No block here", 0, nullptr);
    parse("Use <suggested-replies> like this", 0, nullptr);
    parse("x\n<suggested-replies>\nA\n</suggested-replies>\ntrailing text", 0, nullptr);
    const char* five[] = { "1", "2", "3", "4", "5" };
    parse("<suggested-replies>\n1\n2\n3\n4\n5\n6\n7\n</suggested-replies>", SUGGEST_MAX, five);
    // Overlong lines are dropped, control characters become spaces.
    char longer[400];
    char line[SUGGEST_LEN + 8];
    memset(line, 'a', SUGGEST_LEN);
    line[SUGGEST_LEN] = 0;
    snprintf(longer, sizeof(longer), "<suggested-replies>\n%s\nOK\tthen\n</suggested-replies>", line);
    const char* ok[] = { "OK then" };
    parse(longer, 1, ok);
}

TEST(test_suggest_noop, "suggest: generic do-nothing replies are dropped") {
    const char* rm[] = { "Remove the pr-review-cmd worktree and branch" };
    parse("Done.\n<suggested-replies>\nRemove the pr-review-cmd worktree and branch\nKeep it for now\n</suggested-replies>", 1, rm);
    parse("x\n<suggested-replies>\nRemove the pr-review-cmd worktree and branch\nKeep it as-is.\nNo, thanks!\nNot yet\nLeave it\n</suggested-replies>", 1, rm);
    // All no-op -> no buttons shown (including curly apostrophe and trailing punctuation).
    parse("x\n<suggested-replies>\nKeep them for now\nWe\xE2\x80\x99re done.\nDo nothing\nSkip for now?\n</suggested-replies>", 0, nullptr);
    // Blocking answers, plan approvals and specific choices stay intact.
    const char* keep[] = { "Yes", "No", "Looks good", "Keep the old API" };
    parse("x\n<suggested-replies>\nYes\nNo\nLooks good\nKeep the old API\n</suggested-replies>", 4, keep);
}

TEST(test_suggest_rule, "suggest: rule text") {
    Vec<char> t = {};
    suggest_rule_text("##", &t);
    vec_push(&t, '\0');
    if (g_verbose) printf("%s\n", t.data);
    CHECK(str_starts_with(t.data, "## Suggested replies\n\n"));
    CHECK(strstr(t.data, "1-4") != nullptr && strstr(t.data, "do-nothing") != nullptr);
    // The example in the rule is itself a valid block.
    const char* ex = strstr(t.data, "<suggested-replies>");
    const char* end = ex ? strstr(ex, "</suggested-replies>") : nullptr;
    Suggestions s;
    CHECK(ex && end && suggest_parse(ex, (u32)(end - ex) + 20, &s) && s.count == 2);
    vec_free(&t);
}
