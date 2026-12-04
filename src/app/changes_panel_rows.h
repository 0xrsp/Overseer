#pragma once
// Display rows for the Changes panel's diff view (pure; tests/test_changes.cpp compiles changes_panel_rows.cpp itself):
// hunks of a DiffResult flattened into rows, unified (one column) or split (side by side, deletes paired with the
// inserts that follow them so changed lines sit on one row).
#include "text/diff.h"

constexpr u32 DR_NONE = 0xFFFFFFFFu;

enum DiffRowKind : u8 {
    DR_HUNK,        // hunk header: hunk index in `hunk`
    DR_EQUAL,       // a and b
    DR_DELETE,      // a only
    DR_INSERT,      // b only
    DR_CHANGE,      // split view: a deleted line next to the b line that replaced it
};

struct DiffRow {
    u8 kind;        // DiffRowKind
    u32 a, b;       // line indexes (DR_NONE when absent)
    u32 hunk;
    u32 pair;       // unified view: the row of the paired insert / delete (word highlights), DR_NONE otherwise
};

// Replaces `out` with the rows of `r`. False when memory ran out.
bool diff_rows_build(const DiffResult* r, bool split, Vec<DiffRow>* out);
// Inserted / deleted line counts of an edit script.
void diff_counts(const DiffResult* r, u32* added, u32* deleted);
// Line counts between two texts (bounded diff). False when memory ran out.
bool diff_count_texts(const char* a, u32 a_len, const char* b, u32 b_len, u32* added, u32* deleted);
// "@@ -12,7 +12,9 @@" for hunk h.
void diff_hunk_label(const DiffResult* r, u32 h, char* out, u32 cap);
// Texts with a NUL byte in the first 8 KB are treated as binary.
bool diff_is_binary(const char* s, u32 len);
