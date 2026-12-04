#pragma once
// The "Changes" panel (right): files the active session changed with +/- line counts, and a diff of the selected
// one (unified or side by side, word highlights, syntax colors, line numbers); Open file / Revert file.
// Dev: ADE_DEMO_CHANGES=1 shows demo files when no session is open.
#include "core/types.h"

struct ChangeFile {
    char path[1024];        // absolute
    char rel[512];          // shown: relative to the project root when inside it
    char* before;           // content before the session touched it (malloc'ed; null = didn't exist)
    u32 before_len;
    char* after;            // content now (malloc'ed; null = deleted / unreadable)
    u32 after_len;
    bool existed, exists;
    bool known;             // the session reported the original (revert is only offered then)
    bool binary;            // either side has NUL bytes in its first 8 KB
    bool too_big;           // over CHANGES_FILE_MAX: no diff
    u32 added, deleted;     // line counts
};

constexpr u64 CHANGES_FILE_MAX = 16ull * 1024 * 1024;

// Diff view (changes_panel_diff.cpp). `f` may change identity / content between calls: cached by path + lengths.
void changes_diff_draw(const ChangeFile* f, bool split, f32 height);
void changes_diff_reset();          // drop the cached diff (after a refresh)
