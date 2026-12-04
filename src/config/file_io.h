#pragma once
// Small file helpers over Win32 with UTF-8 paths: whole-file read, atomic replace, append, folders.
#include "core/types.h"

constexpr u32 PATH_CAP = 1024;          // UTF-8 path buffers across config / acct / project

// Reads a whole file into a malloc'ed, NUL-terminated buffer (free with free()). Null when missing, unreadable or
// bigger than `max` bytes.
char* file_read_all(const char* path8, u64 max, u32* len);
// Reads at most `cap - 1` bytes from the start of a file (NUL-terminated). Returns the byte count, ~0u on error.
u32 file_read_head(const char* path8, char* out, u32 cap);
// Writes `data` to `<path>.<tid>.tmp`, flushes, then MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH). Creates the parent
// folders. On failure the old file is untouched.
bool file_write_atomic(const char* path8, const void* data, u32 len);
// Appends to a file (created when missing; parent folders too), optionally FlushFileBuffers. When the file doesn't end
// with '\n' (a torn line from a crash) a '\n' is written first so the new data starts on its own line.
bool file_append_line(const char* path8, const void* data, u32 len, bool flush);
bool file_delete(const char* path8);
bool file_mtime_ms(const char* path8, u64* unix_ms);
// Creates a folder and every missing parent. True when it exists afterwards.
bool dir_create_all(const char* path8);
// Joins `dir` and `name` with one backslash. False (out = "") when it doesn't fit.
bool path_join(char* out, u32 cap, const char* dir, const char* name);
// Folder part of a file path ("C:\a\b.ini" → "C:\a"); "" when there is none.
void path_dir_of(char* out, u32 cap, const char* path8);
