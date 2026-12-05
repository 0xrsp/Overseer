#pragma once
// CommonMark-ish markdown parser (pure) for model output: blocks in a flat tree (ids, not pointers) and the inline
// content of leaf blocks as flat styled spans, so the renderer can lay out runs directly.
//
// Blocks: paragraph, ATX / setext heading, fenced (lang) + indented code, blockquote, bullet / ordered list with task
// items, GFM table with alignment, thematic break. Inlines: text, emphasis / strong, strikethrough, code spans,
// links [t](u), autolinks <u> and bare https:// / www., hard / soft breaks, entities; HTML is kept as text.
// Not supported: link reference definitions, HTML blocks (shown as text).
//
// Bounded for untrusted input: container nesting stops at MD_MAX_DEPTH (deeper markers become text), tables at
// MD_MAX_COLS, no recursion. An unclosed fence at the end is still a code block (MD_UNCLOSED) — streaming.
// md_parse reuses the document's memory: reparsing a growing message each frame doesn't allocate.
#include "zc/vec.h"

constexpr u32 MD_NONE = 0xFFFFFFFFu;
constexpr u32 MD_MAX_DEPTH = 32;            // nested quotes / lists
constexpr u32 MD_MAX_COLS = 64;             // table columns

enum MdBlockKind : u8 {
    MD_DOCUMENT,        // block 0
    MD_PARAGRAPH,       // spans
    MD_HEADING,         // spans; level 1..6
    MD_CODE,            // text / text_len (no trailing newline); info = language word
    MD_QUOTE,
    MD_LIST,            // children: MD_ITEM; MD_ORDERED, MD_LOOSE; number = start
    MD_ITEM,            // MD_TASK, MD_CHECKED
    MD_TABLE,           // children: MD_ROW (first is MD_HEADER); number = column count
    MD_ROW,             // children: MD_CELL (always `number` of the table)
    MD_CELL,            // spans; align
    MD_RULE,
};

enum MdBlockFlags : u8 {
    MD_ORDERED = 1,     // list
    MD_LOOSE = 2,       // list: items separated by blank lines
    MD_TASK = 4,        // item: "[ ]" / "[x]"
    MD_CHECKED = 8,     // item: "[x]"
    MD_FENCED = 16,     // code
    MD_UNCLOSED = 32,   // code: fence never closed (still streaming)
    MD_HEADER = 64,     // row
};

enum MdAlign : u8 { MD_ALIGN_NONE, MD_ALIGN_LEFT, MD_ALIGN_CENTER, MD_ALIGN_RIGHT };

struct MdBlock {
    u8 kind, flags;
    u8 level;               // heading 1..6
    u8 align;               // cell: MdAlign
    u32 parent, first_child, last_child, next;  // MD_NONE when absent
    u32 span_first, span_count;     // paragraph / heading / cell
    u32 text, text_len;     // code: content in buf
    u32 info, info_len;     // code: language (first word of the info string) in buf
    u32 number;             // ordered list: start number; table / row: column count
    u32 src_line;           // 0-based first source line of this block
    u32 src_end_line;       // 0-based exclusive end source line (>= src_line + 1)
};

enum MdSpanStyle : u8 { MD_EM = 1, MD_STRONG = 2, MD_STRIKE = 4, MD_CODE_SPAN = 8 };
enum MdSpanKind : u8 { MD_TEXT, MD_SOFTBREAK, MD_HARDBREAK };

struct MdSpan {
    u8 kind;                // MdSpanKind
    u8 style;               // MdSpanStyle bits
    u16 reserved;
    u32 text, len;          // in buf (MD_TEXT)
    u32 link;               // index + 1 into links; 0 = not a link
};

struct MdLink {
    u32 url, url_len;       // in buf
};

struct MdScratch;           // parser working memory (markdown.cpp)

struct MdDoc {
    Vec<MdBlock> blocks;    // blocks.data[0] = MD_DOCUMENT
    Vec<MdSpan> spans;
    Vec<MdLink> links;
    Vec<char> buf;          // every text the blocks / spans / links point to
    MdScratch* scratch;     // owned, malloc'ed on first parse
};

// Parses len bytes (any input). False when memory ran out (the document is then truncated but consistent).
bool md_parse(MdDoc* d, const char* text, u32 len);
void md_free(MdDoc* d);

inline const MdBlock* md_block(const MdDoc* d, u32 id) { return id < d->blocks.count ? &d->blocks.data[id] : nullptr; }
inline const char* md_buf(const MdDoc* d, u32 off) { return d->buf.data ? d->buf.data + off : ""; }
