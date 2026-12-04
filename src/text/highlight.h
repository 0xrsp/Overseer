#pragma once
// Table-driven syntax highlighter (pure) for code blocks: one row per language (keywords, types, constants,
// comment / string syntax, flags) plus line-based modes for diff, markdown, config files and markup. Produces
// sorted, non-overlapping spans; text not covered by a span is plain. Bounded: linear in the input, no recursion.
#include "core/vec.h"

enum HlClass : u8 {
    HL_TEXT,
    HL_KEYWORD,
    HL_TYPE,
    HL_STRING,
    HL_COMMENT,
    HL_NUMBER,          // numbers and constants (true, null, ...)
    HL_PUNCT,
    HL_FUNCTION,        // identifier followed by '(' / cmdlets / macros
    HL_PREPROC,         // #include, decorators, annotations, attributes
    HL_TAG,             // markup tags, CSS selectors
    HL_ATTR,            // markup attributes, JSON / config keys, CSS properties, -Parameters
    HL_VARIABLE,        // $var
    HL_ADDED,           // diff +
    HL_REMOVED,         // diff -
    HL_META,            // diff headers, fences, front matter
    HL_HEADING,         // markdown headings, diff hunk headers, ini sections
    HL_CLASS_COUNT
};

enum HlLang : u8 {
    HL_NONE, HL_C, HL_PYTHON, HL_JS, HL_TS, HL_JSON, HL_BASH, HL_POWERSHELL, HL_RUST, HL_GO, HL_JAVA, HL_CSHARP,
    HL_HTML, HL_CSS, HL_YAML, HL_TOML, HL_INI, HL_DIFF, HL_SQL, HL_MARKDOWN, HL_LANG_COUNT
};

struct HlSpan {
    u32 start, len;
    u8 cls;             // HlClass
};

// Fence info / file extension ("cpp", "c++", "py", "tsx", "ps1", "sh", "yml", ...) -> HlLang; HL_NONE if unknown.
u8 hl_lang_from_name(const char* name, u32 len);
const char* hl_lang_name(u8 lang);      // display name ("C++", "Python", ...); "" for HL_NONE
// Appends the spans of text[0..len) to out. HL_NONE adds nothing. False when memory ran out.
bool hl_tokenize(u8 lang, const char* text, u32 len, Vec<HlSpan>* out);
