// Markdown block parser (text/markdown.h): CommonMark's two-phase line algorithm — match the open containers
// (quotes, list items), open new ones, then add the rest of the line to a leaf (paragraph, code, table) — without
// recursion. Inline content is parsed when a leaf closes (markdown_inline.cpp).
#include "text/markdown_internal.h"
#include <stdlib.h>
#include <string.h>

namespace {
struct Container {
    u32 block;
    u8 kind;            // MD_DOCUMENT / MD_QUOTE / MD_LIST / MD_ITEM
    char marker;        // list: '-', '+', '*' or '.', ')' (ordered)
    u32 indent;         // item: content column relative to the container's own start
};

struct Line {
    const char* p;
    u32 len, pos;
};

struct ItemStart {
    bool ordered, blank;
    char marker;
    u32 number;
    u32 width;          // indent + marker + spaces up to the content
    u8 task;            // 0 none, 1 "[ ]", 2 "[x]"
    u32 task_width;     // "[x] "
};

struct BlockParser {
    MdDoc* d;
    MdScratch* s;
    Container stack[MD_MAX_DEPTH + 1];
    u32 depth;
    u32 leaf;           // open leaf block, MD_NONE when none
    u8 leaf_kind;
    char fence_ch;
    u32 fence_len, fence_indent;
    u32 para_lines, para_last_start;
    u8 aligns[MD_MAX_COLS];
    u32 cols;
    u32 cur_line;       // 0-based source line currently being processed
    bool prev_blank;
    bool ok;
};
}  // namespace

// ---- small scanners ------------------------------------------------------------------------------------

static u32 indent_at(const Line* l) {
    u32 i = l->pos;
    while (i < l->len && l->p[i] == ' ') ++i;
    return i - l->pos;
}

static bool rest_blank(const Line* l) {
    for (u32 i = l->pos; i < l->len; ++i)
        if (l->p[i] != ' ') return false;
    return true;
}

static char char_at(const Line* l, u32 i) { return i < l->len ? l->p[i] : 0; }

// Thematic break: 3+ of one of * - _ with only spaces between.
static bool is_rule(const Line* l, u32 ind) {
    if (ind > 3) return false;
    const char c = char_at(l, l->pos + ind);
    if (c != '*' && c != '-' && c != '_') return false;
    u32 n = 0;
    for (u32 i = l->pos + ind; i < l->len; ++i) {
        if (l->p[i] == c) ++n;
        else if (l->p[i] != ' ') return false;
    }
    return n >= 3;
}

// Setext underline: =+ or -+ then spaces. Returns the level (1 / 2) or 0.
static u32 setext_level(const Line* l, u32 ind) {
    if (ind > 3) return 0;
    u32 i = l->pos + ind;
    const char c = char_at(l, i);
    if (c != '=' && c != '-') return 0;
    while (i < l->len && l->p[i] == c) ++i;
    while (i < l->len && l->p[i] == ' ') ++i;
    return i == l->len ? (c == '=' ? 1 : 2) : 0;
}

static u32 atx_level(const Line* l, u32 ind) {
    if (ind > 3) return 0;
    u32 i = l->pos + ind, n = 0;
    while (i < l->len && l->p[i] == '#' && n < 7) { ++i; ++n; }
    if (n == 0 || n > 6) return 0;
    return (i == l->len || l->p[i] == ' ') ? n : 0;
}

static bool fence_start(const Line* l, u32 ind, char* ch, u32* n) {
    if (ind > 3) return false;
    u32 i = l->pos + ind;
    const char c = char_at(l, i);
    if (c != '`' && c != '~') return false;
    u32 k = 0;
    while (i < l->len && l->p[i] == c) { ++i; ++k; }
    if (k < 3) return false;
    if (c == '`')
        for (u32 j = i; j < l->len; ++j)
            if (l->p[j] == '`') return false;
    *ch = c;
    *n = k;
    return true;
}

static bool fence_end(const Line* l, char ch, u32 len) {
    const u32 ind = indent_at(l);
    if (ind > 3) return false;
    u32 i = l->pos + ind, k = 0;
    while (i < l->len && l->p[i] == ch) { ++i; ++k; }
    if (k < len) return false;
    while (i < l->len && l->p[i] == ' ') ++i;
    return i == l->len;
}

static bool item_start(const Line* l, u32 ind, ItemStart* it) {
    *it = {};
    u32 i = l->pos + ind;
    const char c = char_at(l, i);
    if (c == '-' || c == '+' || c == '*') {
        it->marker = c;
        ++i;
    } else if (c >= '0' && c <= '9') {
        u32 n = 0, digits = 0;
        while (i < l->len && l->p[i] >= '0' && l->p[i] <= '9' && digits < 10) { n = n * 10 + (u32)(l->p[i] - '0'); ++i; ++digits; }
        if (digits > 9) return false;
        const char d = char_at(l, i);
        if (d != '.' && d != ')') return false;
        it->ordered = true;
        it->marker = d;
        it->number = n;
        ++i;
    } else {
        return false;
    }
    if (i < l->len && l->p[i] != ' ') return false;
    u32 spaces = 0;
    while (i + spaces < l->len && l->p[i + spaces] == ' ') ++spaces;
    const u32 marker_end = i - l->pos;
    if (i + spaces == l->len) {
        it->blank = true;
        it->width = marker_end + 1;
        return true;
    }
    it->width = marker_end + (spaces >= 5 ? 1 : spaces);
    // Task item: "[ ] " / "[x] " right after the marker.
    const u32 t = l->pos + it->width;
    if (t + 2 < l->len && l->p[t] == '[' && l->p[t + 2] == ']' && (t + 3 == l->len || l->p[t + 3] == ' ')) {
        const char m = l->p[t + 1];
        if (m == ' ') it->task = 1;
        else if (m == 'x' || m == 'X') it->task = 2;
        if (it->task) it->task_width = t + 3 < l->len ? 4 : 3;
    }
    return true;
}

// Splits a table row into trimmed cells. Returns the count (cap + 1 when there are more than cap).
static u32 split_cells(const char* p, u32 len, u32* starts, u32* lens, u32 cap) {
    u32 b = 0, e = len;
    while (b < e && p[b] == ' ') ++b;
    while (e > b && p[e - 1] == ' ') --e;
    if (b < e && p[b] == '|') ++b;
    if (e > b && p[e - 1] == '|' && (e - 1 == b || p[e - 2] != '\\')) --e;
    u32 n = 0, cell = b;
    for (u32 i = b; i <= e; ++i) {
        if (i < e && (p[i] != '|' || (i > b && p[i - 1] == '\\'))) continue;
        if (n == cap) return cap + 1;
        u32 cb = cell, ce = i;
        while (cb < ce && p[cb] == ' ') ++cb;
        while (ce > cb && p[ce - 1] == ' ') --ce;
        starts[n] = cb;
        lens[n] = ce - cb;
        ++n;
        cell = i + 1;
    }
    return n;
}

static bool has_pipe(const char* p, u32 len) { return memchr(p, '|', len) != nullptr; }

// GFM delimiter row ("| :-- | --: |"). Fills aligns; returns the column count or 0.
static u32 delimiter_row(const Line* l, u8* aligns) {
    const char* p = l->p + l->pos;
    const u32 len = l->len - l->pos;
    if (!has_pipe(p, len)) return 0;
    u32 starts[MD_MAX_COLS], lens[MD_MAX_COLS];
    const u32 n = split_cells(p, len, starts, lens, MD_MAX_COLS);
    if (n == 0 || n > MD_MAX_COLS) return 0;
    for (u32 c = 0; c < n; ++c) {
        const char* s = p + starts[c];
        u32 k = lens[c];
        if (k == 0) return 0;
        const bool left = s[0] == ':', right = s[k - 1] == ':';
        u32 dashes = 0;
        for (u32 i = left ? 1 : 0; i < (right ? k - 1 : k); ++i) {
            if (s[i] != '-') return 0;
            ++dashes;
        }
        if (dashes == 0) return 0;
        aligns[c] = left && right ? MD_ALIGN_CENTER : right ? MD_ALIGN_RIGHT : left ? MD_ALIGN_LEFT : MD_ALIGN_NONE;
    }
    return n;
}

// ---- blocks --------------------------------------------------------------------------------------------

static MdBlock* blk(BlockParser* bp, u32 id) { return &bp->d->blocks.data[id]; }

static u32 add_block(BlockParser* bp, u32 parent, u8 kind) {
    MdBlock* b = vec_push(&bp->d->blocks);
    if (!b) {
        bp->ok = false;
        return MD_NONE;
    }
    const u32 id = bp->d->blocks.count - 1;
    b->kind = kind;
    b->parent = parent;
    b->first_child = b->last_child = b->next = MD_NONE;
    b->src_line = bp->cur_line;
    b->src_end_line = bp->cur_line + 1;
    if (parent == MD_NONE) return id;
    MdBlock* p = blk(bp, parent);
    // Loose list: a blank line between two items, or between two blocks of one item.
    if (bp->prev_blank && p->first_child != MD_NONE) {
        if (p->kind == MD_LIST) p->flags |= MD_LOOSE;
        else if (p->kind == MD_ITEM && p->parent != MD_NONE) blk(bp, p->parent)->flags |= MD_LOOSE;
    }
    if (p->last_child != MD_NONE) blk(bp, p->last_child)->next = id;
    else p->first_child = id;
    p->last_child = id;
    return id;
}

static u32 top_block(BlockParser* bp) { return bp->stack[bp->depth - 1].block; }

static void parse_inlines(BlockParser* bp, u32 block, const char* src, u32 len) {
    if (!md_parse_inlines(bp->d, bp->s, block, src, len)) bp->ok = false;
}

static void close_leaf(BlockParser* bp, bool at_end = false) {
    if (bp->leaf == MD_NONE) return;
    MdDoc* d = bp->d;
    if (bp->leaf_kind == MD_PARAGRAPH) {
        u32 n = bp->s->para.count;
        while (n > 0 && md_is_space(bp->s->para.data[n - 1])) --n;
        parse_inlines(bp, bp->leaf, bp->s->para.data, n);
    } else if (bp->leaf_kind == MD_CODE) {
        MdBlock* b = blk(bp, bp->leaf);
        u32 n = d->buf.count - b->text;
        if (!(b->flags & MD_FENCED))        // indented code: drop trailing blank lines
            while (n > 0 && (d->buf.data[b->text + n - 1] == '\n' || d->buf.data[b->text + n - 1] == ' ')) --n;
        else if (n > 0 && d->buf.data[b->text + n - 1] == '\n') --n;
        b->text_len = n;
        if (at_end && (b->flags & MD_FENCED)) b->flags |= MD_UNCLOSED;
    }
    bp->leaf = MD_NONE;
    bp->leaf_kind = 0;
}

static void close_to(BlockParser* bp, u32 depth) {
    if (bp->depth > depth) {
        close_leaf(bp);
        bp->depth = depth;
    }
}

static bool push_container(BlockParser* bp, u8 kind, char marker, u32 indent) {
    close_leaf(bp);
    if (bp->depth >= MD_MAX_DEPTH + 1) return false;
    const u32 b = add_block(bp, top_block(bp), kind);
    if (b == MD_NONE) return false;
    bp->stack[bp->depth++] = Container{ b, kind, marker, indent };
    return true;
}

static void para_append(BlockParser* bp, const char* p, u32 len) {
    Vec<char>* v = &bp->s->para;
    if (bp->para_lines && !vec_push(v, '\n')) bp->ok = false;
    bp->para_last_start = v->count;
    if (!vec_append(v, p, len)) bp->ok = false;
    ++bp->para_lines;
    if (bp->leaf != MD_NONE) blk(bp, bp->leaf)->src_end_line = bp->cur_line + 1;
}

static void open_para(BlockParser* bp, const char* p, u32 len) {
    close_leaf(bp);
    const u32 b = add_block(bp, top_block(bp), MD_PARAGRAPH);
    if (b == MD_NONE) return;
    bp->leaf = b;
    bp->leaf_kind = MD_PARAGRAPH;
    bp->s->para.count = 0;
    bp->para_lines = 0;
    para_append(bp, p, len);
}

static void code_line(BlockParser* bp, const char* p, u32 len) {
    if (!vec_append(&bp->d->buf, p, len) || !vec_push(&bp->d->buf, '\n')) bp->ok = false;
    if (bp->leaf != MD_NONE) blk(bp, bp->leaf)->src_end_line = bp->cur_line + 1;
}

static void open_code(BlockParser* bp, bool fenced, const char* info, u32 info_len) {
    close_leaf(bp);
    const u32 b = add_block(bp, top_block(bp), MD_CODE);
    if (b == MD_NONE) return;
    MdBlock* c = blk(bp, b);
    c->flags = fenced ? MD_FENCED : 0;
    c->info = bp->d->buf.count;
    c->info_len = info_len;
    if (!vec_append(&bp->d->buf, info, info_len)) bp->ok = false;
    blk(bp, b)->text = bp->d->buf.count;
    bp->leaf = b;
    bp->leaf_kind = MD_CODE;
}

static void add_row(BlockParser* bp, u32 table, const char* p, u32 len, bool header) {
    u32 starts[MD_MAX_COLS], lens[MD_MAX_COLS];
    u32 n = split_cells(p, len, starts, lens, MD_MAX_COLS);
    if (n > bp->cols) n = bp->cols;
    const u32 row = add_block(bp, table, MD_ROW);
    if (row == MD_NONE) return;
    blk(bp, row)->flags = header ? MD_HEADER : 0;
    blk(bp, row)->number = bp->cols;
    for (u32 c = 0; c < bp->cols && bp->ok; ++c) {
        const u32 cell = add_block(bp, row, MD_CELL);
        if (cell == MD_NONE) return;
        blk(bp, cell)->align = bp->aligns[c];
        if (c < n) parse_inlines(bp, cell, p + starts[c], lens[c]);
        else blk(bp, cell)->span_first = bp->d->spans.count;
    }
}

// The open paragraph's last line is the header row of a table whose delimiter row is `l`.
static bool try_table(BlockParser* bp, const Line* l) {
    u8 aligns[MD_MAX_COLS];
    const u32 cols = delimiter_row(l, aligns);
    if (!cols) return false;
    MdScratch* s = bp->s;
    const char* head = s->para.data + bp->para_last_start;
    const u32 head_len = s->para.count - bp->para_last_start;
    u32 starts[MD_MAX_COLS], lens[MD_MAX_COLS];
    if (!has_pipe(head, head_len) || split_cells(head, head_len, starts, lens, MD_MAX_COLS) != cols) return false;
    u32 table = bp->leaf;
    const u32 hdr_line = bp->cur_line > 0 ? bp->cur_line - 1 : 0;
    if (bp->para_lines > 1) {       // lines before the header stay a paragraph
        parse_inlines(bp, bp->leaf, s->para.data, bp->para_last_start - 1);
        MdBlock* prev_p = blk(bp, bp->leaf);
        prev_p->src_end_line = hdr_line > prev_p->src_line ? hdr_line : prev_p->src_line + 1;
        table = add_block(bp, top_block(bp), MD_TABLE);
        if (table == MD_NONE) return true;
    }
    MdBlock* t = blk(bp, table);
    t->kind = MD_TABLE;
    t->number = cols;
    t->src_line = hdr_line;
    t->src_end_line = bp->cur_line + 1;
    memcpy(bp->aligns, aligns, cols);
    bp->cols = cols;
    bp->leaf = table;
    bp->leaf_kind = MD_TABLE;
    add_row(bp, table, head, head_len, true);
    if (blk(bp, table)->last_child != MD_NONE) {
        MdBlock* hr = blk(bp, blk(bp, table)->last_child);
        hr->src_line = hdr_line;
        hr->src_end_line = bp->cur_line + 1;
    }
    return true;
}

// Lines that end a paragraph instead of continuing it lazily.
static bool starts_leaf(const Line* l) {
    const u32 ind = indent_at(l);
    char c;
    u32 n;
    return fence_start(l, ind, &c, &n) || atx_level(l, ind) || is_rule(l, ind);
}

// ---- one line ------------------------------------------------------------------------------------------

// Returns true when the line counts as blank (for loose lists).
static bool process_line(BlockParser* bp, Line* l) {
    // 1. Continue the open containers.
    u32 matched = 1;
    const bool line_blank = rest_blank(l);
    for (; matched < bp->depth; ++matched) {
        const Container& c = bp->stack[matched];
        if (c.kind == MD_QUOTE) {
            const u32 ind = indent_at(l);
            if (ind > 3 || char_at(l, l->pos + ind) != '>') break;
            l->pos += ind + 1;
            if (char_at(l, l->pos) == ' ') ++l->pos;
        } else if (c.kind == MD_ITEM) {
            if (line_blank) continue;
            if (indent_at(l) < c.indent) break;
            l->pos += c.indent;
        }   // MD_LIST: continues while its items do (decided below)
    }
    const bool all_matched = matched == bp->depth;

    // 2. Code blocks take the line as-is.
    if (bp->leaf_kind == MD_CODE && all_matched) {
        MdBlock* code = blk(bp, bp->leaf);
        if (code->flags & MD_FENCED) {
            if (fence_end(l, bp->fence_ch, bp->fence_len)) {
                code->src_end_line = bp->cur_line + 1;
                close_leaf(bp);
                return false;
            }
            u32 strip = indent_at(l);
            if (strip > bp->fence_indent) strip = bp->fence_indent;
            code_line(bp, l->p + l->pos + strip, l->len - l->pos - strip);
            return false;
        }
        const u32 ind = indent_at(l);
        if (rest_blank(l) || ind >= 4) {
            const u32 skip = ind >= 4 ? 4 : ind;
            code_line(bp, l->p + l->pos + skip, l->len - l->pos - skip);
            return false;
        }
    }

    // 3. New containers.
    const u32 keep = bp->stack[matched - 1].kind == MD_LIST ? matched - 1 : matched;
    u32 opened = 0;
    for (;;) {
        const u32 ind = indent_at(l);
        if (ind >= 4) break;
        const char c = char_at(l, l->pos + ind);
        if (c == '>') {
            if (!opened) close_to(bp, keep);
            if (!push_container(bp, MD_QUOTE, 0, 0)) break;
            l->pos += ind + 1;
            if (char_at(l, l->pos) == ' ') ++l->pos;
            ++opened;
            continue;
        }
        ItemStart it;
        if (is_rule(l, ind) || !item_start(l, ind, &it)) break;
        const Container* list = !opened && bp->stack[matched - 1].kind == MD_LIST ? &bp->stack[matched - 1] : nullptr;
        const bool same_list = list && list->marker == it.marker;
        // A new list may interrupt its own container's paragraph only with a non-empty item starting at 1.
        if (!opened && all_matched && !same_list && bp->leaf_kind == MD_PARAGRAPH && (it.blank || (it.ordered && it.number != 1))) break;
        if (!same_list && (opened ? bp->depth : keep) + 2 > MD_MAX_DEPTH + 1) break;
        if (same_list) {
            close_to(bp, matched);
        } else {
            if (!opened) close_to(bp, keep);
            if (!push_container(bp, MD_LIST, it.marker, 0)) break;
            MdBlock* lb = blk(bp, top_block(bp));
            if (it.ordered) {
                lb->flags |= MD_ORDERED;
                lb->number = it.number;
            }
        }
        if (!push_container(bp, MD_ITEM, 0, it.width)) break;
        MdBlock* ib = blk(bp, top_block(bp));
        if (it.task) ib->flags |= MD_TASK | (it.task == 2 ? MD_CHECKED : 0);
        l->pos = it.blank ? l->len : l->pos + it.width + it.task_width;
        if (l->pos > l->len) l->pos = l->len;
        ++opened;
    }

    // 4. The rest of the line.
    const bool blank = rest_blank(l);
    if (!opened) {
        if (blank) {
            close_to(bp, keep);
            close_leaf(bp);
            return true;
        }
        // Lazy continuation: unmatched containers stay open for a paragraph's continuation text.
        if (bp->leaf_kind == MD_PARAGRAPH && keep < bp->depth && !starts_leaf(l)) {
            const u32 ind = indent_at(l);
            para_append(bp, l->p + l->pos + ind, l->len - l->pos - ind);
            return false;
        }
        close_to(bp, keep);
    }
    if (blank) {
        close_leaf(bp);
        return true;
    }
    const u32 ind = indent_at(l);
    if (ind >= 4) {
        if (bp->leaf_kind == MD_PARAGRAPH) {
            para_append(bp, l->p + l->pos + ind, l->len - l->pos - ind);
        } else {
            open_code(bp, false, "", 0);
            code_line(bp, l->p + l->pos + 4, l->len - l->pos - 4);
        }
        return false;
    }
    char fch;
    u32 flen;
    if (fence_start(l, ind, &fch, &flen)) {
        u32 i = l->pos + ind + flen;
        while (i < l->len && l->p[i] == ' ') ++i;
        u32 e = i;
        while (e < l->len && l->p[e] != ' ' && l->p[e] != '{') ++e;
        open_code(bp, true, l->p + i, e - i);
        bp->fence_ch = fch;
        bp->fence_len = flen;
        bp->fence_indent = ind;
        return false;
    }
    if (const u32 level = atx_level(l, ind)) {
        close_leaf(bp);
        const u32 h = add_block(bp, top_block(bp), MD_HEADING);
        if (h == MD_NONE) return false;
        blk(bp, h)->level = (u8)level;
        u32 b = l->pos + ind + level, e = l->len;
        while (b < e && l->p[b] == ' ') ++b;
        while (e > b && l->p[e - 1] == ' ') --e;
        u32 k = e;                          // closing #s preceded by a space
        while (k > b && l->p[k - 1] == '#') --k;
        if (k < e && (k == b || l->p[k - 1] == ' ')) {
            e = k;
            while (e > b && l->p[e - 1] == ' ') --e;
        }
        parse_inlines(bp, h, l->p + b, e - b);
        return false;
    }
    if (bp->leaf_kind == MD_PARAGRAPH && !opened) {
        if (const u32 level = setext_level(l, ind)) {
            MdBlock* h = blk(bp, bp->leaf);
            h->kind = MD_HEADING;
            h->level = (u8)level;
            h->src_end_line = bp->cur_line + 1;
            close_leaf(bp);
            return false;
        }
    }
    if (is_rule(l, ind)) {
        close_leaf(bp);
        add_block(bp, top_block(bp), MD_RULE);
        return false;
    }
    l->pos += ind;
    if (bp->leaf_kind == MD_PARAGRAPH && !opened && try_table(bp, l)) return false;
    if (bp->leaf_kind == MD_TABLE && !opened && has_pipe(l->p + l->pos, l->len - l->pos)) {
        add_row(bp, bp->leaf, l->p + l->pos, l->len - l->pos, false);
        return false;
    }
    if (bp->leaf_kind == MD_PARAGRAPH) para_append(bp, l->p + l->pos, l->len - l->pos);
    else open_para(bp, l->p + l->pos, l->len - l->pos);
    return false;
}

// Copies one source line into scratch: tabs expanded to 4-column stops, CR dropped, NUL -> U+FFFD.
static bool load_line(Vec<char>* out, const char* p, u32 len) {
    out->count = 0;
    if (!vec_reserve(out, len + 16)) return false;
    u32 col = 0;
    for (u32 i = 0; i < len; ++i) {
        const char c = p[i];
        if (c == '\t') {
            const u32 n = 4 - (col & 3);
            for (u32 k = 0; k < n; ++k)
                if (!vec_push(out, ' ')) return false;
            col += n;
        } else if (c == '\r') {
            continue;
        } else if (c == 0) {
            if (!vec_append(out, "\xEF\xBF\xBD", 3)) return false;
            ++col;
        } else {
            if (!vec_push(out, c)) return false;
            ++col;
        }
    }
    return true;
}

bool md_parse(MdDoc* d, const char* text, u32 len) {
    d->blocks.count = d->spans.count = d->links.count = d->buf.count = 0;
    if (!d->scratch) {
        d->scratch = (MdScratch*)calloc(1, sizeof(MdScratch));
        if (!d->scratch) return false;
    }
    if (!text) len = 0;
    BlockParser bp = {};
    bp.d = d;
    bp.s = d->scratch;
    bp.leaf = MD_NONE;
    bp.ok = true;
    const u32 root = add_block(&bp, MD_NONE, MD_DOCUMENT);
    if (root == MD_NONE) return false;
    bp.stack[0] = Container{ root, MD_DOCUMENT, 0, 0 };
    bp.depth = 1;
    u32 i = 0;
    while (i < len && bp.ok) {
        const char* nl = (const char*)memchr(text + i, '\n', len - i);
        const u32 e = nl ? (u32)(nl - text) : len;
        if (!load_line(&bp.s->line, text + i, e - i)) {
            bp.ok = false;
            break;
        }
        Line l = { bp.s->line.data, bp.s->line.count, 0 };
        bp.prev_blank = process_line(&bp, &l);
        ++bp.cur_line;
        i = e + 1;
    }
    close_leaf(&bp, true);
    // Propagate exact bounding [src_line, src_end_line) up to parent containers.
    for (u32 bi = d->blocks.count; bi > 1; --bi) {
        const MdBlock* c = &d->blocks.data[bi - 1];
        if (c->parent < d->blocks.count) {
            MdBlock* p = &d->blocks.data[c->parent];
            if (c->src_line < p->src_line) p->src_line = c->src_line;
            if (c->src_end_line > p->src_end_line) p->src_end_line = c->src_end_line;
        }
    }
    return bp.ok;
}

void md_free(MdDoc* d) {
    vec_free(&d->blocks);
    vec_free(&d->spans);
    vec_free(&d->links);
    vec_free(&d->buf);
    if (d->scratch) {
        md_scratch_free(d->scratch);
        free(d->scratch);
    }
    *d = {};
}
