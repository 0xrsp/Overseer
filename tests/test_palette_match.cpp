// Command palette matching (text/palette_match.h).
#include "test.h"
#include "text/palette_match.h"
#include <string.h>

static i32 score(const char* label, const char* q, const char* extra = "") { return pal_score(label, extra, q, nullptr); }

TEST(test_palette_match_basic, "palette: words must all match") {
    CHECK(score("Zoom in", "") == 0);
    CHECK(score("Zoom in", "   ") == 0);
    CHECK(score("Zoom in", "zoom") > 0);
    CHECK(score("Zoom in", "ZOOM IN") > 0);
    CHECK(score("Zoom in", "in zoom") > 0);
    CHECK(score("Zoom in", "zoom out") < 0);
    CHECK(score("Zoom in", "q") < 0);
    CHECK(score("Reset layout", "lay") > 0);
    // Words from the group / keywords match too, below the label.
    CHECK(score("Font size", "appearance", "Settings General Appearance") > 0);
    CHECK(score("Font size", "font appearance", "Settings General Appearance") > score("Font size", "appearance", "Settings General Appearance"));
    CHECK(score("Font size", "nothing", "Settings General Appearance") < 0);
    CHECK(score("x", "x", nullptr) > 0);
    CHECK(pal_score(nullptr, nullptr, "x", nullptr) < 0);
}

TEST(test_palette_match_rank, "palette: start > word start > inside > initials") {
    const i32 start = score("Search all chats", "sea");
    const i32 word = score("Find in chat", "cha");
    const i32 inside = score("Research", "sea");
    CHECKF(start > word && word > inside, "%d %d %d", start, word, inside);
    // Shorter labels win ties; an exact label beats a longer one that starts with it.
    CHECK(score("Settings", "settings") > score("Settings folder", "settings"));
    CHECK(score("Theme", "theme") > score("Theme: Dark", "theme"));
    // Initials: "sac" → Search all chats ranks above a scattered subsequence.
    const i32 initials = score("Search all chats", "sac");
    const i32 scattered = score("Bundled tools and agents", "sac");
    CHECKF(initials > 0 && scattered < 0, "%d %d", initials, scattered);
    CHECK(score("Search all chats", "sac") > score("Snapshot cache", "sac"));
    // Case step counts as a word start.
    CHECK(score("McpServer", "ms") > score("Mismatch", "ms"));
}

TEST(test_palette_match_strict, "palette: letters in order only as starts of words") {
    // Each run of matched letters has to start a word: initials and word prefixes.
    CHECK(score("Zoom in", "zoin") > 0);
    CHECK(score("Search all chats", "seallch") > 0);
    CHECK(score("Show diagnostics", "sdiag") > 0);
    CHECK(score("Show diagnostics", "sdc") < 0);                 // 'c' is inside "diagnostics"
    CHECK(score("Open Scratchpad", "sac") < 0);
    CHECK(score("Saved instructions", "sac") < 0);
    CHECK(score("Watch CI of pull requests agents open", "clean", "Settings General New sessions github gh checks") < 0);
    // Fewer pieces rank higher.
    CHECK(score("Zoom in", "zoin") > score("Zoom out in", "zoin"));
    // One or two letters match only at a word start, in the label or the keywords.
    CHECK(score("Disabled", "ab") < 0);
    CHECK(score("Disabled", "sab") > 0);
    CHECK(score("Font size", "ral", "Settings General") < 0);
    CHECK(score("Font size", "gen", "Settings General") > 0);
}

TEST(test_palette_match_typos, "palette: neighboring keys and swapped letters") {
    // o sits between i / p, under 9 / 0, over k / l.
    const char* const NEAR_O = "ipkl90";
    for (const char* c = NEAR_O; *c; ++c) {
        char q[8] = "zoom";
        q[2] = *c;
        CHECKF(score("Zoom in", q) > 0, "%s", q);
    }
    CHECK(score("Zoom in", "zqom") < 0);                         // q isn't near o
    CHECK(score("Zoom in", "xoom") > 0);                         // first letter too
    CHECK(score("Theme: Dark", "thmee") > 0);                    // swapped neighbors
    // Below the exact match, and the typo is highlighted.
    CHECK(score("Zoom in", "zoom") > score("Zoom in", "zoim"));
    CHECK(score("Zoom out", "zoom") > score("Zoom in", "zoim"));
    u8 hl[PAL_HL_MAX];
    CHECK(pal_score("Zoom in", "", "zoim", hl) > 0);
    CHECK(hl[0] && hl[3] && !hl[4]);
    // Words under 4 letters must be exact; 8+ letters may have two typos.
    CHECK(score("Zoom in", "zpm") < 0);
    CHECK(score("Settings", "setyinfs") > 0);
    CHECK(score("Settings", "sdtyinfs") < 0);
    // Keywords too, below a label typo.
    CHECK(score("Font size", "appearancr", "Settings General Appearance") > 0);
    // A typo only at a word start.
    CHECK(score("Reset layout", "ayout") > 0);                   // exact, inside a word
    CHECK(score("Reset layout", "aiout") < 0);
}

TEST(test_palette_match_typos_len, "palette: a left-out or doubled letter") {
    // A letter of the label left out (also a space), not the word's first.
    CHECK(score("Settings", "setings") > 0);
    CHECK(score("Reset layout", "lyout") > 0);
    CHECK(score("Zoom in", "zoomin") > 0);
    CHECK(score("Zoom in", "oomi") < 0);
    // A letter typed twice; any other extra letter doesn't count.
    CHECK(score("Zoom in", "zooom") > 0);
    CHECK(score("Settings", "seettings") > 0);
    CHECK(score("Zoom in", "zoxom") < 0);
    // Below the exact word, and the whole matched part is highlighted.
    CHECK(score("Settings", "settings") > score("Settings", "setings"));
    u8 hl[PAL_HL_MAX];
    CHECK(pal_score("Settings folder", "", "setings", hl) > 0);
    CHECK(hl[0] && hl[7] && !hl[8]);
    CHECK(pal_score("Zoom in", "", "zooom", hl) > 0);
    CHECK(hl[3] && !hl[4]);
    // They share the typo budget with the other kinds: one under 8 letters, two from 8.
    CHECK(score("Settings", "setinsg") < 0);                     // left out + swapped, 7 letters
    CHECK(score("Settings", "seetings") > 0);                    // doubled + left out, 8 letters
}

TEST(test_palette_match_hl, "palette: highlight marks matched label bytes") {
    u8 hl[PAL_HL_MAX];
    CHECK(pal_score("Zoom in", "", "in", hl) > 0);
    CHECK(!hl[0] && hl[5] && hl[6]);
    CHECK(pal_score("Search all chats", "", "sac", hl) > 0);
    CHECK(hl[0] && hl[7] && hl[11]);
    u32 n = 0;
    for (u32 i = 0; i < PAL_HL_MAX; ++i) n += hl[i];
    CHECKF(n == 3, "%u", n);
    // Matched only in extra: nothing highlighted.
    CHECK(pal_score("Font size", "General", "general", hl) > 0);
    n = 0;
    for (u32 i = 0; i < PAL_HL_MAX; ++i) n += hl[i];
    CHECK(n == 0);
    // A label longer than the map is safe to match at its end.
    char big[400];
    memset(big, 'a', sizeof(big) - 2);
    big[sizeof(big) - 2] = 'z';
    big[sizeof(big) - 1] = 0;
    CHECK(pal_score(big, "", "aaz", hl) > 0);
    // Overlong query words are cut, not overflowed.
    char q[300];
    memset(q, 'a', sizeof(q) - 1);
    q[sizeof(q) - 1] = 0;
    CHECK(pal_score(big, "", q, hl) > 0);
}

TEST(test_palette_match_typos_cost, "palette: typo search stays bounded on long input") {
    // Many word starts that all begin like the query, and a 64-letter word that nearly matches each: must return
    // quickly (the step budget), whatever the answer.
    char label[200], q[80];
    for (u32 i = 0; i < 199; ++i) label[i] = (i % 3 == 2) ? ' ' : 'a';
    label[199] = 0;
    for (u32 i = 0; i < 79; ++i) q[i] = 'a';
    q[79] = 0;
    q[40] = 's';
    for (int i = 0; i < 200; ++i) (void)pal_score(label, label, q, nullptr);
    CHECK(true);
}
