#pragma once
// Pure helpers of the ade UI tools (app/ade_mcp_ui.cpp): notification text, the file types open_file shows, and
// bounded unified diff text of a changed file.
#include "zc/vec.h"

// One display line from an agent's text: line breaks / tabs become spaces, invalid UTF-8 and hidden / control
// characters (zc/text.h text_clean) dropped, runs of spaces collapsed, trimmed, at most `max_bytes` bytes (cut at a
// character boundary, "..." added). Returns the length (out is NUL-terminated when cap > 0).
u32 show_one_line(const char* s, u32 max_bytes, char* out, u32 cap);

enum ShowKind : u8 {
    SHOW_REFUSE,        // never opened: runnable, rendered as a page (html / svg / xml), unknown or no type
    SHOW_IMAGE,         // png / jpeg / gif / webp: the app's image viewer
    SHOW_DOCUMENT,      // plain documents and source text: their default program (zc/pathsafe.h path_plain_document
                        // plus source / data text types)
};
// What open_file does with a file by its name. Anything zc/pathsafe.h path_opens_as_program flags is SHOW_REFUSE,
// whatever its type.
u8 show_file_kind(const char* path);

// Unified diff of a file's two versions for an agent: "--- <name>" / "+++ <name>" ("/dev/null" for a side that
// didn't exist), "@@" hunks with 3 lines of context. Appends at most `budget` bytes to `out` (the last line cut at a
// character boundary with "..."), then a "... (diff cut: N more lines)" note when it didn't fit (the note may go
// over the budget by its own length). *cut reports that. False when memory ran out.
bool show_diff_text(const char* name, const char* a, u32 a_len, bool a_exists, const char* b, u32 b_len, bool b_exists,
                    u32 budget, Vec<char>* out, bool* cut);
