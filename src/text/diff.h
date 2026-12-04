#pragma once
// Line diff (pure): Myers O(ND) over hashed lines (common prefix / suffix trimmed first). When the edit distance
// exceeds a cap the middle falls back to delete-all + add-all, so time and memory stay bounded. Grouped into
// unified-diff hunks with context; optional intra-line (word) ranges for a changed line pair.
#include "core/vec.h"

enum DiffKind : u8 { DIFF_EQUAL, DIFF_DELETE, DIFF_INSERT };

struct DiffOp {
    u8 kind;            // DiffKind
    u32 a_line;         // line index in a (EQUAL / DELETE)
    u32 b_line;         // line index in b (EQUAL / INSERT)
};

struct DiffHunk {
    u32 a_start, a_count;   // 0-based first line / count in a
    u32 b_start, b_count;
    u32 first_op, op_count; // range in DiffResult.ops
};

struct DiffLine {
    u32 off, len;       // without the line break
};

struct DiffResult {
    Vec<DiffLine> a, b;     // lines of both texts
    Vec<DiffOp> ops;        // full edit script, in order
    Vec<DiffHunk> hunks;
    bool truncated;         // the cap was hit: part of the script is a whole replace
};

constexpr u32 DIFF_DEFAULT_MAX_D = 1000;     // edit distance cap: trace memory is ~4 (D+1)^2 bytes

// Diffs a against b by lines. `context` lines around changes per hunk. False when memory ran out.
bool diff_lines(DiffResult* r, const char* a, u32 a_len, const char* b, u32 b_len, u32 context = 3,
                u32 max_d = DIFF_DEFAULT_MAX_D);
void diff_free(DiffResult* r);
// Appends unified diff text ("--- a", "+++ b", "@@ -1,3 +1,4 @@", ...) to out.
void diff_unified(const DiffResult* r, const char* a, const char* b, const char* a_name, const char* b_name, Vec<char>* out);

// Intra-line changes between one deleted and one inserted line: byte ranges of a / b that differ (words, runs of
// spaces and single punctuation are the units). Returns false when memory ran out.
struct DiffRange {
    u32 off, len;
};
bool diff_words(const char* a, u32 a_len, const char* b, u32 b_len, Vec<DiffRange>* a_out, Vec<DiffRange>* b_out);
