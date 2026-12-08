#pragma once
// Command palette matching (DESIGN.md §12): how well a typed query matches an item. Pure: tested with byte strings.
#include "zc/types.h"

constexpr u32 PAL_HL_MAX = 192;         // the highlight map covers label bytes [0, PAL_HL_MAX)
constexpr u32 PAL_TOKEN_MAX = 64;       // longer query words are cut

// Scores `query` against an item's `label` (shown) and `extra` (searched but not highlighted: its group, keywords).
// Every whitespace-separated query word has to match, ASCII case-insensitively: as a substring of the label (best at
// its start, then at a word start), else of `extra`, else as a subsequence of the label (initials: "sac" finds
// "Search all chats"). Returns -1 when a word doesn't match, else >= 0 (higher = better; shorter labels win ties).
// An empty query scores 0. hl (optional, PAL_HL_MAX bytes) gets 1 at the label bytes the words matched, 0 elsewhere.
i32 pal_score(const char* label, const char* extra, const char* query, u8* hl);
