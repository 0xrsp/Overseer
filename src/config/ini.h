#pragma once
// Generic ini reader / writer. Pure (no Win32): text in, text out. Used by the app config, accounts, projects and
// usage files; each typed loader picks the keys it knows.
//
// Format
// - `[Section]` headers and `Key=Value` lines. Section and key names are case-insensitive. Sections may repeat (list
//   sections such as [McpServer]) and keys may repeat inside a section (list values such as Rule=); a single-value
//   lookup takes the last occurrence.
// - A line whose first non-blank character is `;` or `#` is a comment. There are no trailing comments: values may
//   contain `;` and `#` (command lines, PATH lists).
// - Values are trimmed. A value in double quotes is unescaped: \\ \" \n \r \t \xHH (other backslashes stay as they
//   are, so a hand-written "C:\dir" works). The writer quotes only values that need it (leading / trailing blanks, a
//   leading quote, control characters), so plain paths are written as they are.
// - UTF-8 with or without BOM, CRLF or LF. Lines longer than INI_LINE_MAX are skipped whole; lines without '=' are
//   ignored; keys before the first header belong to an unnamed section ""; a malformed header still starts a new
//   (unknown) section so its keys never land in the previous one.
// - Unknown sections and keys are kept in the IniDoc but the typed loaders ignore them and their writers don't write
//   them back (the files are ours; hand-added keys we don't know are dropped on the next save).
#include "core/vec.h"

constexpr u32 INI_NONE = 0xFFFFFFFFu;
constexpr u32 INI_LINE_MAX = 256 * 1024;

struct IniEntry {
    u32 key, value;         // offsets into IniDoc.strs (NUL-terminated)
};

struct IniSection {
    u32 name;               // offset into IniDoc.strs
    u32 first, count;       // entries[first .. first + count)
};

struct IniDoc {
    Vec<IniSection> sections;
    Vec<IniEntry> entries;
    Vec<char> strs;
};

// Parses `len` bytes (the doc is cleared first). False only when out of memory; malformed lines are skipped.
bool ini_parse(IniDoc* d, const char* text, u64 len);
void ini_free(IniDoc* d);

// Next section named `name` after index `after` (INI_NONE: from the start); INI_NONE when there is none.
u32 ini_section(const IniDoc* d, const char* name, u32 after = INI_NONE);
inline const char* ini_section_name(const IniDoc* d, u32 sec) { return d->strs.data + d->sections.data[sec].name; }
// Next entry index of `key` in section `sec` after entry `after` (INI_NONE: from the section's start).
u32 ini_next(const IniDoc* d, u32 sec, const char* key, u32 after = INI_NONE);
inline const char* ini_key(const IniDoc* d, u32 e) { return d->strs.data + d->entries.data[e].key; }
inline const char* ini_value(const IniDoc* d, u32 e) { return d->strs.data + d->entries.data[e].value; }
bool ini_has(const IniDoc* d, u32 sec, const char* key);

// Last value of `key` in section `sec` (sec may be INI_NONE), else `def`.
const char* ini_get(const IniDoc* d, u32 sec, const char* key, const char* def = "");
// Typed lookups: `def` when missing or malformed; numbers are clamped to [lo, hi].
bool ini_get_bool(const IniDoc* d, u32 sec, const char* key, bool def);
i64 ini_get_i64(const IniDoc* d, u32 sec, const char* key, i64 def, i64 lo, i64 hi);
u64 ini_get_u64(const IniDoc* d, u32 sec, const char* key, u64 def);
f32 ini_get_f32(const IniDoc* d, u32 sec, const char* key, f32 def, f32 lo, f32 hi);
// Bounded copy of a value into a fixed buffer (truncated on a UTF-8 boundary). Leaves `out` alone when missing.
void ini_get_str(const IniDoc* d, u32 sec, const char* key, char* out, u32 cap);

// Value parsers ("1/true/yes/on", "0/false/no/off"; decimal integers; finite floats).
bool ini_parse_bool(const char* v, bool* out);
bool ini_parse_i64(const char* v, i64* out);
bool ini_parse_u64(const char* v, u64* out);
bool ini_parse_f32(const char* v, f32* out);

// ---- writer: appends CRLF lines to `out` (kept NUL-terminated) ----
void ini_put_section(Vec<char>* out, const char* name);        // blank line before it unless `out` is empty
void ini_put(Vec<char>* out, const char* key, const char* value);
void ini_put_n(Vec<char>* out, const char* key, const char* value, u32 len);
void ini_put_u64(Vec<char>* out, const char* key, u64 v);
void ini_put_i64(Vec<char>* out, const char* key, i64 v);
void ini_put_bool(Vec<char>* out, const char* key, bool v);
void ini_put_f32(Vec<char>* out, const char* key, f32 v);     // shortest text that reads back as the same f32
void ini_put_comment(Vec<char>* out, const char* text);        // "; text" (line breaks become spaces)
