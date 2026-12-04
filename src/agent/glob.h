#pragma once
// Pure path and pattern helpers shared by the tools and the permission engine (no Win32, unit-tested with strings):
// lexical path normalization + root containment, glob matching, a flat wildcard for command strings, and a small
// regex engine (Pike VM, linear time) for grep when ripgrep is missing.
#include "core/types.h"

constexpr u32 PATH_CAP = 2048;      // UTF-8 bytes for any path the tools handle

// Resolves a model-supplied path against `base` (an absolute, normalized path) into a normalized absolute path:
// backslashes, `.` / `..` resolved, no trailing separator except a drive root ("C:\"). Accepts either slash,
// drive-absolute ("C:/x"), UNC ("//srv/share/x"), "\\?\" prefixes, Git Bash drive paths ("/c/x"), "/x" and "x" as
// relative to `base`. False for empty / too long / drive-relative ("C:x") paths, control or wildcard characters,
// ':' inside a component (alternate data streams), device paths ("\\.\") and ".." above the drive root.
bool path_resolve(const char* base, const char* path, char* out, u32 cap);
// Both normalized. ASCII case-insensitive, component-boundary aware ("C:\ab" is not inside "C:\a").
bool path_inside(const char* path, const char* root);
bool path_ieq(const char* a, const char* b);
// Root-relative form with forward slashes ("src/a.c", "." for the root itself); false when outside the root.
bool path_relative(const char* root, const char* path, char* out, u32 cap);

// Glob over '/'-separated paths ('\' is treated as '/'): `*` and `?` within a segment, `**` as a whole segment for
// any number of segments (zero included), `[abc]` / `[a-z]` / `[!x]` / `[^x]`, `{a,b}` alternatives (nested).
// Case-insensitive (ASCII) unless GLOB_CASE.
enum GlobFlags : u32 { GLOB_CASE = 1 };
bool glob_match(const char* pattern, const char* path, u32 flags = 0);
// Leading segments without wildcards, excluding the last segment ("src/app/**/*.cpp" -> "src/app", "*.ts" -> "").
u32 glob_literal_prefix(const char* pattern, char* out, u32 cap);
bool glob_has_magic(const char* pattern);
// Flat wildcard for command strings: `*` matches any run (slashes and spaces included), `?` one character.
bool wild_match(const char* pattern, const char* s);

// ---- regex subset ----
// Literals, `.`, `[...]` / `[^...]` (ranges, \d \w \s inside), \d \D \w \W \s \S \b \B, escapes (\. \t \n ...), `^`,
// `$`, groups `(...)` / `(?:...)`, `|`, quantifiers `* + ? {n} {n,} {n,m}` (lazy `?` suffix accepted; matching only
// answers "is there a match"). No backreferences or lookaround. Linear time in the input (Pike VM).
constexpr u32 RE_MAX_INST = 1024;
constexpr u32 RE_MAX_RANGES = 512;

struct ReInst {
    u8 op, neg;
    u16 pad;
    u32 x, y;
};
struct ReRange { u32 lo, hi; };

struct Regex {
    ReInst inst[RE_MAX_INST];
    ReRange ranges[RE_MAX_RANGES];
    u32 ninst, nranges;
    bool icase;
    // Scratch for re_search (one search at a time per Regex).
    u16 list[2][RE_MAX_INST];
    u32 mark[RE_MAX_INST];
    u32 gen;
};

bool re_compile(Regex* re, const char* pattern, bool icase, char* err, u32 cap);
bool re_search(Regex* re, const char* s, u32 len);
