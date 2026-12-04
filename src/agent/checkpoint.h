#pragma once
// Checkpoints (DESIGN.md 6): before a turn's first write to a file, its old content is saved so the Changes panel can
// diff against it and Rewind can restore it. One directory per session:
//     blobs/<sha256 hex>   old contents, content-addressed (shared across turns and files)
//     index.log            append-only, one line per event:
//                            "w <turn> <sha256 hex | -> <path>"  state before the turn's first write ('-' = absent)
//                            "r <turn>"                           rewound to before <turn>: earlier entries >= turn void
// Crash safety: a blob is fully written (temp + rename) before its index line; a torn last line is ignored.
// Not thread-safe: the agent loop runs writing tools one at a time. Shell side effects are not covered.
#include "agent/glob.h"
#include "core/vec.h"

struct CpEntry {
    u32 turn;
    u32 path;           // offset in Checkpoints.strs
    u8 hash[32];
    bool existed;
};

struct Checkpoints {
    char dir[PATH_CAP];
    Vec<CpEntry> entries;   // time order
    Vec<char> strs;
    u32 turn;
    void* index;            // index.log handle
};

bool cp_open(Checkpoints* cp, const char* dir, char* err, u32 cap);
void cp_close(Checkpoints* cp);
void cp_begin_turn(Checkpoints* cp, u32 turn);
// Saves `path`'s current content (normalized absolute path) unless it was already saved in this turn.
bool cp_before_write(Checkpoints* cp, const char* path, char* err, u32 cap);
// Files changed since the start of `from_turn`: NUL-separated absolute paths in first-change order. Returns the count.
u32 cp_changed_files(const Checkpoints* cp, u32 from_turn, Vec<char>* out);
// Content of `path` at the start of `from_turn` (Changes panel diff base); *existed = false when it didn't exist.
// False when the file wasn't written since then (or its blob is missing).
bool cp_original(const Checkpoints* cp, const char* path, u32 from_turn, Vec<char>* out, bool* existed);
// Restores every file written in turns >= to_turn to its content before to_turn (files that didn't exist are
// deleted). `report` (may be null) gets one line per file. On full success those entries are voided (logged);
// returns false when any file couldn't be restored (nothing voided, so it can be retried).
bool cp_rewind(Checkpoints* cp, u32 to_turn, Vec<char>* report);
