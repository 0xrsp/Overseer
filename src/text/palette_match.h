#pragma once
// Command palette matching (DESIGN.md §12): how well a typed query matches an item. Pure: tested with byte strings.
#include "zc/types.h"

constexpr u32 PAL_HL_MAX = 192;         // the highlight map covers label bytes [0, PAL_HL_MAX)
constexpr u32 PAL_TOKEN_MAX = 64;       // longer query words are cut

// Scores `query` against an item's `label` (shown) and `extra` (searched but not highlighted: its group, keywords).
// Every whitespace-separated query word has to match, ASCII case-insensitively, the first way that works:
//   1. a substring of the label: at its start, at a word start, or (3+ letters) inside a word;
//   2. the start of a word of `extra`;
//   3. starts of label words in order, fewer pieces first ("sac" → Search all chats, "zoin" → Zoom in);
//   4. words of 4+ letters: a label word start, else an `extra` one, with a typo (two from 8 letters) — a neighboring
//      QWERTY key (o ↔ i p k l 9 0), two swapped letters, a left-out letter ("setings") or a doubled one ("zooom").
// Returns -1 when a word doesn't match, else >= 0 (higher = better; typos below exact matches; shorter labels win ties).
// An empty query scores 0. hl (optional, PAL_HL_MAX bytes) gets 1 at the label bytes the words matched, 0 elsewhere.
i32 pal_score(const char* label, const char* extra, const char* query, u8* hl);
