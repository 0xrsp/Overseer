#pragma once
// Language rows shared by the highlighter files (text/highlight*.cpp). Not for other areas.
#include "text/highlight.h"

enum HlMode : u8 { HM_CODE, HM_MARKUP, HM_CONFIG, HM_DIFF, HM_MARKDOWN };

enum HlFlags : u32 {
    HF_HASH_COMMENT = 1 << 0,       // '#' starts a comment (at a word start)
    HF_SLASH_COMMENT = 1 << 1,      // "//" and "/* */"
    HF_DASH_COMMENT = 1 << 2,       // "--" (SQL)
    HF_PS_BLOCK = 1 << 3,           // "<# #>" (PowerShell)
    HF_PREPROC = 1 << 4,            // '#' at line start is a directive (C)
    HF_TRIPLE = 1 << 5,             // """ / ''' strings (Python)
    HF_BACKTICK = 1 << 6,           // `...` strings (JS template, Go raw), may span lines
    HF_SINGLE_QUOTE = 1 << 7,       // '...' strings
    HF_DOLLAR_VAR = 1 << 8,         // $name, ${...} (shells)
    HF_DOLLAR_IDENT = 1 << 9,       // '$' is an identifier char (JS, Java)
    HF_DASH_IDENT = 1 << 10,        // '-' inside identifiers (CSS, cmdlets)
    HF_DASH_PARAM = 1 << 11,        // -Name at a word start is a parameter / operator (PowerShell)
    HF_NOCASE = 1 << 12,            // case-insensitive keywords
    HF_AT_META = 1 << 13,           // @name is a decorator / annotation
    HF_UPPER_TYPE = 1 << 14,        // Capitalized identifiers are types
    HF_LIFETIME = 1 << 15,          // 'a lifetimes and name! macros (Rust)
    HF_VERBATIM = 1 << 16,          // @"..." strings (C#)
    HF_JSON_KEYS = 1 << 17,         // "key": is an attribute
    HF_CSS = 1 << 18,               // selectors / properties by brace depth, #hex
    HF_STR_PREFIX = 1 << 19,        // r"", b"", f"" prefixes (Python, Rust)
};

struct HlLangDef {
    u8 lang, mode;
    u32 flags;
    const char* display;
    const char* aliases;            // space-separated, lowercase
    const char* keywords;           // space-separated
    const char* types;
    const char* consts;
};

const HlLangDef* hl_lang_def(u8 lang);
bool hl_in_list(const char* list, const char* w, u32 n, bool nocase);

// Span builder: appends a span, merging with the previous one when it is adjacent and of the same class.
bool hl_push(Vec<HlSpan>* out, u32 start, u32 len, u8 cls);

bool hl_code(const HlLangDef* def, const char* t, u32 len, Vec<HlSpan>* out);
bool hl_markup(const char* t, u32 len, Vec<HlSpan>* out);
bool hl_config(const HlLangDef* def, const char* t, u32 len, Vec<HlSpan>* out);
bool hl_diff(const char* t, u32 len, Vec<HlSpan>* out);
bool hl_markdown(const char* t, u32 len, Vec<HlSpan>* out);
