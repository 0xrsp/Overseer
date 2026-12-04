#pragma once
// html2md internals shared by html2md.cpp (element stack, tag handlers) and html2md_out.cpp (markdown writer).
#include "text/html2md.h"

constexpr u32 H2M_MAX_LISTS = 32;
constexpr u32 H2M_MAX_COLS = 64;
constexpr u32 H2M_MAX_CELLS = 20000;

struct H2mList {
    bool ordered;
    u32 next;           // next item number
    u32 indent;         // width of the current item's marker ("- " = 2, "10. " = 4)
};

struct H2mCell {
    u32 start, len;     // in H2mTable.text
    u32 colspan;
};

struct H2mTable {
    Vec<char> text;
    Vec<H2mCell> cells;
    Vec<u32> row_first;     // first cell index of each row
    bool in_cell;
    bool caption;           // collecting the caption (stored as cell 0 of a pseudo row when present)
    u32 caption_start, caption_len;
};

struct H2m {
    Vec<char>* out;
    u32 max_out;
    bool full;              // output limit reached: conversion stops

    // writer state (main output)
    u32 want_nl;            // newlines wanted before the next content (0..2)
    u32 nl_quote;           // quote depth when the break was requested (prefix of the blank line)
    bool at_bol;            // at the start of a line, prefix not yet written
    bool space;             // collapsed whitespace pending
    bool glue;              // drop the pending space before the next content (after a prefix / opening marker)
    u32 quote;
    H2mList lists[H2M_MAX_LISTS];
    u32 list_depth;
    char marker[16];        // pending list marker for the next line
    char prefix[16];        // pending heading / definition prefix

    // contexts
    u32 in_heading, in_link, in_code, in_strong, in_em, in_del;
    u32 pre_depth;
    Vec<char> pre;          // <pre> text being collected
    char pre_lang[32];
    u32 table_depth;
    H2mTable tbl;
    u32 serial;             // bumped whenever the write target changes (marks are only valid within one target)
};

Vec<char>* h2m_target(H2m* c);
bool h2m_inline_only(const H2m* c);
void h2m_write(H2m* c, const char* s, u32 len);
inline void h2m_puts(H2m* c, const char* s) { h2m_write(c, s, (u32)__builtin_strlen(s)); }
// Before any visible content: pending newlines + line prefix, or the pending space.
void h2m_begin(H2m* c);
void h2m_break(H2m* c, u32 n);
void h2m_br(H2m* c);
// Decoded text with whitespace collapsed (or kept verbatim inside <pre>).
void h2m_text(H2m* c, const char* s, u32 len);
void h2m_url(H2m* c, const char* base, const char* ref, u32 len);
// Rewrites target[mark..] as an inline code span (backtick fence sized to the content).
void h2m_code_close(H2m* c, u32 mark);
void h2m_pre_flush(H2m* c);
void h2m_table_cell_begin(H2m* c, u32 colspan);
void h2m_table_cell_end(H2m* c);
void h2m_table_row(H2m* c);
void h2m_table_flush(H2m* c);
