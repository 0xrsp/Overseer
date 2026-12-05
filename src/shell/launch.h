#pragma once
// Pieces of a terminal launch that are easy to get wrong (the terminal itself is sane-win-term's library): the
// environment extras and a program's command line.
#include "zc/types.h"

// Environment extras for a terminal: the "NAME=value\n" lines of `base` (may be null), then the `extras` entries
// ("NAME=VALUE" each); a later entry replaces an earlier one with the same name (case-insensitive). Output:
// "NAME=value\n" lines. False (out = "") when an entry is malformed (no name, no '=', CR / LF inside) or the result
// doesn't fit.
bool shell_env_merge(const char* base, const char* const* extras, u32 extra_count, char* out, u32 cap);
// Command line running `exe` (+ " " + `args` when given): quoted when needed; .cmd / .bat files run through
// "%ComSpec% /c" (CreateProcess can't start them directly). False when it doesn't fit.
bool shell_program_cmdline(const char* exe, const char* args, char* out, u32 cap);
// `path` as one command-line token: wrapped in double quotes when it contains spaces / tabs and isn't quoted yet.
// Returns false when it doesn't fit.
bool shell_quote_path(const char* path, char* out, u32 cap);
