// html2md markdown writer: line prefixes (quotes, list indentation), whitespace collapsing, code spans / fences,
// pipe tables.
#include "core/json.h"
#include "text/html2md_internal.h"
#include <stdio.h>
#include <string.h>

namespace {
inline bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

u32 longest_run(const char* s, u32 len, char ch) {
    u32 best = 0, cur = 0;
    for (u32 i = 0; i < len; ++i) {
        cur = s[i] == ch ? cur + 1 : 0;
        if (cur > best) best = cur;
    }
    return best;
}
}  // namespace

Vec<char>* h2m_target(H2m* c) {
    if (c->table_depth && c->tbl.in_cell) return &c->tbl.text;
    return c->out;
}

bool h2m_inline_only(const H2m* c) { return c->in_heading || c->in_link || c->table_depth; }

void h2m_write(H2m* c, const char* s, u32 len) {
    Vec<char>* t = h2m_target(c);
    if (t->count + len > c->max_out) {
        if (t == c->out) c->full = true;
        return;
    }
    buf_append(t, s, len);
}

static void write_quote_prefix(H2m* c, u32 depth, bool blank) {
    for (u32 i = 0; i < depth; ++i) h2m_write(c, blank && i + 1 == depth ? ">" : "> ", blank && i + 1 == depth ? 1 : 2);
}

// Quote markers + list indentation; the pending list marker replaces the innermost level's indentation.
static void write_prefix(H2m* c, bool with_marker) {
    write_quote_prefix(c, c->quote, false);
    const bool marker = with_marker && c->marker[0];
    u32 indent = 0;
    const u32 levels = marker && c->list_depth ? c->list_depth - 1 : c->list_depth;
    for (u32 i = 0; i < levels; ++i) indent += c->lists[i].indent;
    static const char SPACES[] = "                                                                ";
    while (indent) {
        const u32 n = indent < 64 ? indent : 64;
        h2m_write(c, SPACES, n);
        indent -= n;
    }
    if (marker) {
        h2m_puts(c, c->marker);
        c->marker[0] = 0;
    }
}

void h2m_begin(H2m* c) {
    if (h2m_target(c) != c->out) {
        if (c->space && !c->glue && c->tbl.text.count) h2m_write(c, " ", 1);
        c->space = c->glue = false;
        return;
    }
    if (c->want_nl && c->out->count) {
        h2m_write(c, "\n", 1);
        for (u32 i = 1; i < c->want_nl; ++i) {
            write_quote_prefix(c, c->nl_quote < c->quote ? c->nl_quote : c->quote, true);
            h2m_write(c, "\n", 1);
        }
        c->at_bol = true;
    }
    c->want_nl = 0;
    if (c->at_bol) {
        write_prefix(c, true);
        if (c->prefix[0]) {
            h2m_puts(c, c->prefix);
            c->prefix[0] = 0;
        }
        c->at_bol = false;
        c->glue = true;
    }
    if (c->space && !c->glue) h2m_write(c, " ", 1);
    c->space = c->glue = false;
}

void h2m_break(H2m* c, u32 n) {
    if (h2m_inline_only(c)) {
        c->space = true;
        return;
    }
    if (c->list_depth && n > 1) n = 1;
    if (!c->want_nl) c->nl_quote = c->quote;
    if (n > c->want_nl) c->want_nl = n;
    c->space = false;
}

void h2m_br(H2m* c) {
    if (c->pre_depth && !h2m_inline_only(c)) {
        if (c->pre.count < c->max_out) buf_append(&c->pre, "\n", 1);
        return;
    }
    if (h2m_inline_only(c)) {
        c->space = true;
        return;
    }
    if (!c->out->count) return;
    if (!c->want_nl) c->nl_quote = c->quote;
    c->want_nl = c->want_nl ? 2 : 1;
    c->space = false;
}

static void put_word(H2m* c, const char* s, u32 len) {
    h2m_begin(c);
    if (h2m_target(c) == &c->tbl.text) {    // pipes would split the cell
        u32 i = 0;
        while (i < len) {
            const char* p = (const char*)memchr(s + i, '|', len - i);
            const u32 e = p ? (u32)(p - s) : len;
            h2m_write(c, s + i, e - i);
            if (e == len) break;
            h2m_write(c, "\\|", 2);
            i = e + 1;
        }
        return;
    }
    h2m_write(c, s, len);
}

void h2m_text(H2m* c, const char* s, u32 len) {
    Vec<char> d = {};
    html_decode_append(&d, s, len);
    if (c->pre_depth && !h2m_inline_only(c)) {
        if (c->pre.count + d.count <= c->max_out) buf_append(&c->pre, d.data, d.count);
        vec_free(&d);
        return;
    }
    u32 i = 0;
    while (i < d.count) {
        if (is_ws(d.data[i])) {
            c->space = true;
            ++i;
            continue;
        }
        u32 e = i;
        while (e < d.count && !is_ws(d.data[e])) ++e;
        put_word(c, d.data + i, e - i);
        i = e;
    }
    vec_free(&d);
}

void h2m_url(H2m* c, const char* base, const char* ref, u32 len) {
    Vec<char> u = {};
    Vec<char> raw = {};
    html_decode_append(&raw, ref, len);
    html_resolve_url(base, raw.data ? raw.data : "", raw.count, &u);
    for (u32 i = 0; i < u.count; ++i) {
        const char ch = u.data[i];
        char esc[4];
        if (ch == ' ' || ch == '(' || ch == ')' || ch == '<' || ch == '>' || ch == '"' || ch == '|') {
            snprintf(esc, sizeof(esc), "%%%02X", (unsigned)(u8)ch);
            h2m_write(c, esc, 3);
        } else if (ch != '\n' && ch != '\r' && ch != '\t') {
            h2m_write(c, &ch, 1);
        }
    }
    vec_free(&u);
    vec_free(&raw);
}

void h2m_code_close(H2m* c, u32 mark) {
    Vec<char>* t = h2m_target(c);
    if (mark > t->count) return;
    const u32 len = t->count - mark;
    if (!len) return;
    Vec<char> body = {};
    buf_append(&body, t->data + mark, len);
    t->count = mark;
    const u32 ticks = longest_run(body.data, len, '`') + 1;
    const bool pad = body.data[0] == '`' || body.data[len - 1] == '`';
    for (u32 i = 0; i < ticks; ++i) h2m_write(c, "`", 1);
    if (pad) h2m_write(c, " ", 1);
    h2m_write(c, body.data, len);
    if (pad) h2m_write(c, " ", 1);
    for (u32 i = 0; i < ticks; ++i) h2m_write(c, "`", 1);
    vec_free(&body);
}

void h2m_pre_flush(H2m* c) {
    Vec<char>* p = &c->pre;
    u32 start = 0, end = p->count;
    if (end && p->data[0] == '\n') start = 1;                       // the newline right after <pre> is not content
    else if (end > 1 && p->data[0] == '\r' && p->data[1] == '\n') start = 2;
    while (end > start && is_ws(p->data[end - 1])) --end;
    while (start < end) {       // leading blank lines
        u32 k = start;
        while (k < end && (p->data[k] == ' ' || p->data[k] == '\t' || p->data[k] == '\r')) ++k;
        if (k < end && p->data[k] == '\n') start = k + 1;
        else break;
    }
    if (start < end) {
        const u32 ticks = longest_run(p->data + start, end - start, '`') >= 3 ? longest_run(p->data + start, end - start, '`') + 1 : 3;
        h2m_break(c, 2);
        h2m_begin(c);
        for (u32 i = 0; i < ticks; ++i) h2m_write(c, "`", 1);
        h2m_puts(c, c->pre_lang);
        u32 i = start;
        while (i <= end && !c->full) {
            u32 e = i;
            while (e < end && p->data[e] != '\n') ++e;
            u32 le = e;
            if (le > i && p->data[le - 1] == '\r') --le;
            h2m_write(c, "\n", 1);
            if (le > i) {
                write_prefix(c, false);
                h2m_write(c, p->data + i, le - i);
            }
            i = e + 1;
        }
        h2m_write(c, "\n", 1);
        write_prefix(c, false);
        for (u32 k = 0; k < ticks; ++k) h2m_write(c, "`", 1);
        h2m_break(c, 2);
    }
    p->count = 0;
    c->pre_lang[0] = 0;
}

// ---- tables ----

void h2m_table_row(H2m* c) {
    H2mTable* t = &c->tbl;
    if (t->row_first.count && t->row_first.data[t->row_first.count - 1] == t->cells.count) return;   // empty row reused
    vec_push(&t->row_first, t->cells.count);
}

void h2m_table_cell_begin(H2m* c, u32 colspan) {
    H2mTable* t = &c->tbl;
    if (!t->row_first.count) h2m_table_row(c);
    t->in_cell = true;
    ++c->serial;
    c->space = false;
    c->glue = true;
    if (t->cells.count < H2M_MAX_CELLS) {
        H2mCell cell = { t->text.count, 0, colspan ? colspan : 1 };
        vec_push(&t->cells, cell);
    }
}

void h2m_table_cell_end(H2m* c) {
    H2mTable* t = &c->tbl;
    if (!t->in_cell) return;
    if (t->caption) {
        t->caption_len = t->text.count - t->caption_start;
        t->caption = false;
    } else if (t->cells.count) {
        H2mCell* cell = &t->cells.data[t->cells.count - 1];
        cell->len = t->text.count - cell->start;
    }
    t->in_cell = false;
    c->space = false;
    ++c->serial;
}

static void write_cell_text(H2m* c, const H2mCell* cell) {
    const char* s = c->tbl.text.data + cell->start;
    u32 len = cell->len;
    while (len && s[0] == ' ') { ++s; --len; }
    while (len && s[len - 1] == ' ') --len;
    h2m_write(c, s, len);
}

static void flush_paragraph(H2m* c, const char* s, u32 len) {
    while (len && s[0] == ' ') { ++s; --len; }
    while (len && s[len - 1] == ' ') --len;
    if (!len) return;
    h2m_break(c, 2);
    h2m_begin(c);
    h2m_write(c, s, len);
}

void h2m_table_flush(H2m* c) {
    H2mTable* t = &c->tbl;
    const u32 rows = t->row_first.count;
    u32 cols = 0;
    for (u32 r = 0; r < rows; ++r) {
        const u32 first = t->row_first.data[r];
        const u32 last = r + 1 < rows ? t->row_first.data[r + 1] : t->cells.count;
        u32 n = 0;
        for (u32 k = first; k < last; ++k) n += t->cells.data[k].colspan;
        if (n > cols) cols = n;
    }
    if (cols > H2M_MAX_COLS) cols = H2M_MAX_COLS;
    if (t->caption_len) flush_paragraph(c, t->text.data + t->caption_start, t->caption_len);
    if (cols == 1 || (rows == 1 && cols <= 2) || h2m_inline_only(c)) {
        // Layout table (one column / one row): its cells are paragraphs.
        for (u32 k = 0; k < t->cells.count; ++k) flush_paragraph(c, t->text.data + t->cells.data[k].start, t->cells.data[k].len);
    } else if (cols) {
        h2m_break(c, 2);
        bool first_line = true;
        for (u32 r = 0; r < rows && !c->full; ++r) {
            const u32 first = t->row_first.data[r];
            const u32 last = r + 1 < rows ? t->row_first.data[r + 1] : t->cells.count;
            if (first == last) continue;
            if (first_line) h2m_begin(c);
            else {
                h2m_write(c, "\n", 1);
                write_prefix(c, false);
            }
            h2m_write(c, "|", 1);
            u32 used = 0;
            for (u32 k = first; k < last && used < cols; ++k) {
                h2m_write(c, " ", 1);
                write_cell_text(c, &t->cells.data[k]);
                h2m_write(c, " |", 2);
                ++used;
                for (u32 s = 1; s < t->cells.data[k].colspan && used < cols; ++s, ++used) h2m_write(c, "  |", 3);
            }
            for (; used < cols; ++used) h2m_write(c, "  |", 3);
            if (first_line) {
                h2m_write(c, "\n", 1);
                write_prefix(c, false);
                h2m_write(c, "|", 1);
                for (u32 k = 0; k < cols; ++k) h2m_write(c, " --- |", 6);
                first_line = false;
            }
        }
        h2m_break(c, 2);
    }
    t->text.count = t->cells.count = t->row_first.count = 0;
    t->in_cell = t->caption = false;
    t->caption_start = t->caption_len = 0;
}
