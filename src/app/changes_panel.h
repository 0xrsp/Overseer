#pragma once
// The "Changes" panel (right): files the active session changed with +/- line counts, and a diff of the selected
// one (unified or side by side, word highlights, syntax colors, line numbers); Open file / Revert file.
// Dev: ADE_DEMO_CHANGES=1 shows demo files when no session is open.
#include "zc/vec.h"

struct AgentSession;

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

// ---- for the ade tools (app/ade_mcp_ui.cpp) ----

// [UI] The changed files of an open session as the panel lists them (sess_changed_files + sess_original against the
// disk now), shown paths relative to `root` (may be null). Replaces `out`'s entries (changes_free them).
void changes_load(AgentSession* s, const char* root, Vec<ChangeFile>* out);
void changes_free(Vec<ChangeFile>* files);          // contents and the array
// Index of the file `path` names (absolute, or relative as shown; either slash, any case), -1 when none.
i32 changes_find(const ChangeFile* files, u32 n, const char* path);
// Puts back the content from before the session (only for f->known): restores the file, or deletes one the session
// created. False when that failed (in use, read-only).
bool changes_revert_file(const ChangeFile* f);
// [UI] Brings the panel forward (panel_focus) and re-reads the active session's files; `path` (changes_find; may be
// null / "") gets selected once they are loaded.
void changes_show(const char* path);
// [UI] Re-reads the files on the next frame (after a change made elsewhere).
void changes_reload();
