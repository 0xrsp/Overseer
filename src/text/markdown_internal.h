#pragma once
// Shared between the block parser (markdown.cpp) and the inline parser (markdown_inline.cpp). Not for other areas.
#include "text/markdown.h"

struct MdToken;                 // markdown_inline.cpp

struct MdScratch {
    Vec<char> line;             // current line, tabs expanded
    Vec<char> para;             // open paragraph's lines joined with '\n'
    Vec<MdToken> tokens;        // inline tokens of one leaf
    Vec<u32> brackets;          // inline: open '[' tokens
};

void md_scratch_free(MdScratch* s);

// Parses inline content src[0..len) (lines separated by '\n') into spans appended to d->spans; sets the block's
// span_first / span_count. False when memory ran out.
bool md_parse_inlines(MdDoc* d, MdScratch* s, u32 block, const char* src, u32 len);

// Byte classes shared by both parsers.
inline bool md_is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
inline bool md_is_punct(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}
inline bool md_buf_put(Vec<char>* b, const char* s, u32 n) { return vec_append(b, s, n); }
