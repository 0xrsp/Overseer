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

TEST(test_palette_match_rank, "palette: start > word start > inside > initials > scattered") {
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
    CHECK(score("Show diagnostics", "sdc") > 0);
    CHECK(score("Search all chats", "sac") > score("Snapshot cache", "sac"));
    // Case step counts as a word start.
    CHECK(score("McpServer", "ms") > score("Mismatch", "ms"));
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
    CHECK(pal_score(big, "", "az", hl) > 0);
    // Overlong query words are cut, not overflowed.
    char q[300];
    memset(q, 'a', sizeof(q) - 1);
    q[sizeof(q) - 1] = 0;
    CHECK(pal_score(big, "", q, hl) > 0);
}
