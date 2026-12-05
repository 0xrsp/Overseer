// Pure UTF-8 text buffer, selection, undo/redo, VS Code-style editing operations, and search/replace.
#include "text/text_edit.h"
#include <stdint.h>
#include <string.h>

namespace {

constexpr u32 MAX_UNDO_OPS = 1024u;
constexpr u32 MAX_UNDO_BYTES = 16u * 1024u * 1024u;
constexpr u32 MAX_COALESCE_STEP = 64u;
constexpr u32 MAX_COALESCE_DEL_TOTAL = 4096u;
constexpr u32 MAX_BRACKET_SCAN = 64u * 1024u;

enum WordClass : u8 {
    WC_NEWLINE = 0,
    WC_SPACE = 1,
    WC_WORD = 2,
    WC_PUNCT = 3,
};

bool is_word_byte(u8 c) {
    return c >= 0x80u || c == '_' || (c >= '0' && c <= '9') || ((c | 0x20u) >= 'a' && (c | 0x20u) <= 'z');
}

WordClass classify_byte(char ch) {
    const u8 c = (u8)ch;
    if (c == '\n') return WC_NEWLINE;
    if (c == ' ' || c == '\t') return WC_SPACE;
    if (is_word_byte(c)) return WC_WORD;
    return WC_PUNCT;
}

bool is_horiz_ws(char c) { return c == ' ' || c == '\t'; }

char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

bool ensure_nul(TextBuf* b) {
    if (!vec_reserve(&b->text, b->text.count + 1u)) return false;
    b->text.data[b->text.count] = '\0';
    return true;
}

bool ensure_out_nul(Vec<char>* out) {
    if (!vec_reserve(out, out->count + 1u)) return false;
    out->data[out->count] = '\0';
    return true;
}

u32 utf8_lead_len(u8 c) {
    if (c < 0x80u) return 1u;
    if ((c & 0xE0u) == 0xC0u) return 2u;
    if ((c & 0xF0u) == 0xE0u) return 3u;
    if ((c & 0xF8u) == 0xF0u) return 4u;
    return 0u;
}

u32 clamp_utf8_boundary(const char* s, u32 len, u32 off) {
    if (off >= len) return len;
    if (off == 0 || !s) return 0;
    if (((u8)s[off] & 0xC0u) != 0x80u) return off;
    u32 p = off;
    while (p > 0 && ((u8)s[p] & 0xC0u) == 0x80u && (off - p) < 4u) --p;
    const u32 expected = utf8_lead_len((u8)s[p]);
    if (expected > 1u && p + expected <= len && off < p + expected) {
        bool valid = true;
        for (u32 k = 1u; k < expected; ++k) {
            if (((u8)s[p + k] & 0xC0u) != 0x80u) {
                valid = false;
                break;
            }
        }
        if (valid) return p;
    }
    return off;
}

bool rebuild_lines(TextBuf* b) {
    b->lines.count = 0;
    if (!vec_push(&b->lines, 0u)) return false;
    if (!b->text.data || b->text.count == 0) return true;
    const char* base = b->text.data;
    const char* cur = base;
    const char* end = base + b->text.count;
    while (cur < end) {
        const char* nl = (const char*)memchr(cur, '\n', (size_t)(end - cur));
        if (!nl) break;
        const u32 next_start = (u32)((nl - base) + 1);
        if (!vec_push(&b->lines, next_start)) return false;
        cur = nl + 1;
    }
    return true;
}

// Applies a raw text replacement [start, end) -> ins[0..ins_len) and updates b->lines atomically.
// Caller guarantees ins does not alias b->text.data when ins_len > 0.
bool apply_raw_replace(TextBuf* b, u32 start, u32 end, const char* ins, u32 ins_len) {
    const u32 del_len = end - start;
    const u64 new_len64 = (u64)b->text.count - (u64)del_len + (u64)ins_len;
    if (new_len64 > (u64)TEXT_BUF_MAX_BYTES) return false;
    const u32 new_len = (u32)new_len64;

    const u32 l0 = text_buf_line_of(b, start);
    const u32 l1 = text_buf_line_of(b, end);
    const u32 removed_lines = l1 - l0;

    u32 added_lines = 0;
    if (ins_len > 0 && ins) {
        const char* cur = ins;
        const char* ins_end = ins + ins_len;
        while (cur < ins_end) {
            const char* nl = (const char*)memchr(cur, '\n', (size_t)(ins_end - cur));
            if (!nl) break;
            ++added_lines;
            cur = nl + 1;
        }
    }

    const u32 old_line_count = b->lines.count;
    const u32 new_line_count = old_line_count - removed_lines + added_lines;

    if (!vec_reserve(&b->text, new_len + 1u)) return false;
    if (!vec_reserve(&b->lines, new_line_count)) return false;

    const u32 tail_len = b->text.count - end;
    if (tail_len > 0 && ins_len != del_len) {
        memmove(b->text.data + start + ins_len, b->text.data + end, tail_len);
    }
    if (ins_len > 0 && ins) {
        memcpy(b->text.data + start, ins, ins_len);
    }
    b->text.count = new_len;
    b->text.data[new_len] = '\0';

    const u32 tail_lines = old_line_count - (l1 + 1u);
    const u32 new_tail_idx = l0 + 1u + added_lines;
    if (tail_lines > 0 && added_lines != removed_lines) {
        memmove(b->lines.data + new_tail_idx, b->lines.data + l1 + 1u, (size_t)tail_lines * sizeof(u32));
    }
    const i64 delta = (i64)ins_len - (i64)del_len;
    if (delta != 0) {
        for (u32 i = 0; i < tail_lines; ++i) {
            b->lines.data[new_tail_idx + i] = (u32)((i64)b->lines.data[new_tail_idx + i] + delta);
        }
    }
    if (added_lines > 0) {
        u32 slot = l0 + 1u;
        const char* cur = ins;
        const char* ins_end = ins + ins_len;
        while (cur < ins_end) {
            const char* nl = (const char*)memchr(cur, '\n', (size_t)(ins_end - cur));
            if (!nl) break;
            b->lines.data[slot++] = start + (u32)((nl - ins) + 1);
            cur = nl + 1;
        }
    }
    b->lines.count = new_line_count;
    return true;
}

bool normalize_newlines(const char* s, u32 len, Vec<char>* out) {
    out->count = 0;
    if (len == 0) return true;
    if (!vec_reserve(out, len)) return false;
    u32 w = 0;
    for (u32 i = 0; i < len; ++i) {
        if (s[i] == '\r') {
            out->data[w++] = '\n';
            if (i + 1u < len && s[i + 1u] == '\n') ++i;
        } else {
            out->data[w++] = s[i];
        }
    }
    out->count = w;
    return true;
}

bool has_newline(const char* s, u32 len) { return len > 0 && memchr(s, '\n', len) != nullptr; }

bool has_ws_after_word_boundary(const char* prev_data, u32 prev_len, const char* ins, u32 ins_len) {
    if (ins_len == 0) return false;
    if (prev_len > 0 && !is_horiz_ws(prev_data[prev_len - 1u]) && is_horiz_ws(ins[0])) return true;
    for (u32 i = 1u; i < ins_len; ++i) {
        if (!is_horiz_ws(ins[i - 1u]) && is_horiz_ws(ins[i])) return true;
    }
    return false;
}

void trim_undo_bytes_tail(TextBuf* b) {
    if (b->undo.count == 0) {
        b->undo_bytes.count = 0;
        return;
    }
    u32 max_end = 0;
    for (u32 i = 0; i < b->undo.count; ++i) {
        const TextUndoOp& op = b->undo.data[i];
        if (op.del_len > 0 && op.del_off + op.del_len > max_end) max_end = op.del_off + op.del_len;
        if (op.ins_len > 0 && op.ins_off + op.ins_len > max_end) max_end = op.ins_off + op.ins_len;
    }
    b->undo_bytes.count = max_end;
}

void compact_undo_history(TextBuf* b) {
    while (b->undo.count > 0 && (b->undo.count >= MAX_UNDO_OPS || b->undo_bytes.count >= MAX_UNDO_BYTES)) {
        u32 drop = b->undo.count / 2u;
        if (drop == 0) drop = 1u;
        while (drop < b->undo.count && b->undo.data[drop].group_id != 0 &&
               b->undo.data[drop].group_id == b->undo.data[drop - 1u].group_id) {
            ++drop;
        }
        if (drop >= b->undo.count) {
            b->undo.count = 0;
            b->undo_bytes.count = 0;
            b->undo_pos = 0;
            break;
        }
        const u32 keep = b->undo.count - drop;
        u32 min_off = UINT32_MAX;
        for (u32 i = drop; i < b->undo.count; ++i) {
            const TextUndoOp& op = b->undo.data[i];
            if (op.del_len > 0 && op.del_off < min_off) min_off = op.del_off;
            if (op.ins_len > 0 && op.ins_off < min_off) min_off = op.ins_off;
        }
        if (min_off == UINT32_MAX) {
            b->undo_bytes.count = 0;
        } else if (min_off > 0) {
            const u32 keep_bytes = b->undo_bytes.count - min_off;
            if (keep_bytes > 0) memmove(b->undo_bytes.data, b->undo_bytes.data + min_off, keep_bytes);
            b->undo_bytes.count = keep_bytes;
        }
        memmove(b->undo.data, b->undo.data + drop, (size_t)keep * sizeof(TextUndoOp));
        b->undo.count = keep;
        b->undo_pos = (b->undo_pos > drop) ? (b->undo_pos - drop) : 0u;
        if (min_off != UINT32_MAX && min_off > 0) {
            for (u32 i = 0; i < b->undo.count; ++i) {
                TextUndoOp& op = b->undo.data[i];
                if (op.del_len > 0) op.del_off -= min_off;
                else op.del_off = 0;
                if (op.ins_len > 0) op.ins_off -= min_off;
                else op.ins_off = 0;
            }
        }
    }
}

void selected_line_range(const TextBuf* b, u32* out_first, u32* out_last) {
    u32 a = 0, z = 0;
    const bool has_sel = text_buf_sel_range(b, &a, &z);
    const u32 l0 = text_buf_line_of(b, a);
    u32 l1 = text_buf_line_of(b, z);
    if (has_sel && l1 > l0 && z == text_buf_line_start(b, l1)) {
        --l1;
    }
    *out_first = l0;
    *out_last = l1;
}

u32 visual_col_at(const TextBuf* b, u32 offset) {
    const u32 line = text_buf_line_of(b, offset);
    const u32 tw = b->tab_width ? b->tab_width : 4u;
    u32 p = text_buf_line_start(b, line);
    u32 vcol = 0;
    while (p < offset) {
        if (b->text.data[p] == '\t') {
            vcol += tw - (vcol % tw);
            ++p;
        } else {
            p = text_utf8_next(b->text.data, b->text.count, p);
            ++vcol;
        }
    }
    return vcol;
}

bool bracket_info(char c, char* partner, bool* is_open) {
    switch (c) {
        case '(': *partner = ')'; *is_open = true; return true;
        case ')': *partner = '('; *is_open = false; return true;
        case '[': *partner = ']'; *is_open = true; return true;
        case ']': *partner = '['; *is_open = false; return true;
        case '{': *partner = '}'; *is_open = true; return true;
        case '}': *partner = '{'; *is_open = false; return true;
        default: return false;
    }
}

void move_vertical_step(TextBuf* b, i32 delta, bool extend_sel, bool clamp_ends) {
    const u32 nlines = text_buf_line_count(b);
    u32 base = b->cursor;
    if (!extend_sel && b->anchor != b->cursor && clamp_ends) {
        u32 a = 0, z = 0;
        text_buf_sel_range(b, &a, &z);
        base = (delta < 0) ? a : z;
    }
    u32 line = 0, col = 0;
    text_buf_pos_of(b, base, &line, &col);
    if (b->desired_col == UINT32_MAX) b->desired_col = col;

    u32 target_off = 0;
    if (delta < 0) {
        const u32 mag = (u32)(-(i64)delta);
        if (line == 0 && clamp_ends) {
            target_off = 0;
        } else {
            const u32 target_line = (mag >= line) ? 0u : (line - mag);
            target_off = text_buf_offset_of(b, target_line, b->desired_col);
        }
    } else if (delta > 0) {
        const u32 mag = (u32)delta;
        if (line + 1u >= nlines && clamp_ends) {
            target_off = b->text.count;
        } else {
            const u32 target_line = (line + mag >= nlines) ? (nlines - 1u) : (line + mag);
            target_off = text_buf_offset_of(b, target_line, b->desired_col);
        }
    } else {
        target_off = base;
    }

    b->cursor = target_off;
    if (!extend_sel) b->anchor = target_off;
    b->coalesce_broken = true;
}

u32 adjust_offset_after_edit(u32 off, u32 edit_pos, u32 del_len, u32 ins_len, bool stick_left_at_pos) {
    if (ins_len > 0 && del_len == 0) {
        if (stick_left_at_pos && off == edit_pos) return edit_pos;
        if (off >= edit_pos) return off + ins_len;
        return off;
    }
    if (del_len > 0 && ins_len == 0) {
        if (off <= edit_pos) return off;
        if (off < edit_pos + del_len) return edit_pos;
        return off - del_len;
    }
    if (off <= edit_pos) return off;
    if (off < edit_pos + del_len) return edit_pos + ins_len;
    return off - del_len + ins_len;
}

bool match_at(const char* text, u32 pos, const char* query, u32 qlen, bool case_sensitive) {
    if (case_sensitive) return memcmp(text + pos, query, qlen) == 0;
    for (u32 i = 0; i < qlen; ++i) {
        if (ascii_lower(text[pos + i]) != ascii_lower(query[i])) return false;
    }
    return true;
}

bool check_whole_word(const char* text, u32 len, u32 pos, const char* query, u32 qlen) {
    if (is_word_byte((u8)query[0])) {
        if (pos > 0 && is_word_byte((u8)text[pos - 1u])) return false;
    }
    if (is_word_byte((u8)query[qlen - 1u])) {
        if (pos + qlen < len && is_word_byte((u8)text[pos + qlen])) return false;
    }
    return true;
}

} // namespace

// --- Lifecycle ---

void text_buf_init(TextBuf* b, u32 tab_width) {
    *b = {};
    b->tab_width = tab_width ? tab_width : 4u;
    b->desired_col = UINT32_MAX;
    b->next_state_id = 1u;
    b->cur_state_id = 1u;
    b->saved_state_id = 1u;
    b->next_group_id = 1u;
    b->coalesce_broken = true;
    ensure_nul(b);
    vec_push(&b->lines, 0u);
}

void text_buf_free(TextBuf* b) {
    vec_free(&b->text);
    vec_free(&b->lines);
    vec_free(&b->undo);
    vec_free(&b->undo_bytes);
    *b = {};
}

bool text_buf_load(TextBuf* b, const char* raw, u32 len) {
    if (len > TEXT_BUF_MAX_BYTES) return false;
    if (len > 0 && !raw) return false;

    bool has_bom = false;
    if (len >= 3u && (u8)raw[0] == 0xEFu && (u8)raw[1] == 0xBBu && (u8)raw[2] == 0xBFu) {
        has_bom = true;
        raw += 3u;
        len -= 3u;
    }

    if (!vec_reserve(&b->text, len + 1u)) return false;

    bool crlf = false;
    u32 w = 0;
    for (u32 i = 0; i < len; ++i) {
        if (raw[i] == '\r') {
            if (i + 1u < len && raw[i + 1u] == '\n') {
                crlf = true;
                ++i;
            }
            b->text.data[w++] = '\n';
        } else {
            b->text.data[w++] = raw[i];
        }
    }
    b->text.count = w;
    b->text.data[w] = '\0';

    if (!rebuild_lines(b)) return false;

    b->has_bom = has_bom;
    b->crlf = crlf;
    b->cursor = 0;
    b->anchor = 0;
    b->desired_col = UINT32_MAX;
    b->undo.count = 0;
    b->undo_bytes.count = 0;
    b->undo_pos = 0;
    b->group_depth = 0;
    b->cur_group_id = 0;
    b->coalesce_broken = true;
    ++b->edit_gen;
    const u64 sid = ++b->next_state_id;
    b->cur_state_id = sid;
    b->saved_state_id = sid;
    return true;
}

bool text_buf_serialize(const TextBuf* b, Vec<char>* out) {
    out->count = 0;
    const u32 nlines = text_buf_line_count(b);
    const u32 extra_bom = b->has_bom ? 3u : 0u;
    const u32 extra_cr = (b->crlf && nlines > 1u) ? (nlines - 1u) : 0u;
    const u64 total64 = (u64)b->text.count + (u64)extra_bom + (u64)extra_cr;
    if (total64 >= 0xFFFFFFFFull) return false;
    if (!vec_reserve(out, (u32)total64 + 1u)) return false;

    if (b->has_bom) {
        const char bom[3] = { (char)0xEF, (char)0xBB, (char)0xBF };
        if (!vec_append(out, bom, 3u)) return false;
    }
    if (!b->crlf) {
        if (b->text.count > 0 && !vec_append(out, b->text.data, b->text.count)) return false;
    } else {
        for (u32 i = 0; i < nlines; ++i) {
            const u32 s = text_buf_line_start(b, i);
            const u32 e = text_buf_line_end(b, i);
            if (e > s && !vec_append(out, b->text.data + s, e - s)) return false;
            if (i + 1u < nlines) {
                if (!vec_append(out, "\r\n", 2u)) return false;
            }
        }
    }
    return ensure_out_nul(out);
}

void text_buf_mark_saved(TextBuf* b) {
    b->saved_state_id = b->cur_state_id;
    b->coalesce_broken = true;
}

bool text_buf_dirty(const TextBuf* b) { return b->cur_state_id != b->saved_state_id; }

const char* text_buf_cstr(const TextBuf* b) { return (b && b->text.data) ? b->text.data : ""; }

// --- Line & position queries ---

u32 text_buf_line_count(const TextBuf* b) { return b->lines.count ? b->lines.count : 1u; }

u32 text_buf_line_start(const TextBuf* b, u32 line) {
    if (b->lines.count == 0) return 0u;
    if (line >= b->lines.count) return b->text.count;
    return b->lines.data[line];
}

u32 text_buf_line_end(const TextBuf* b, u32 line) {
    if (b->lines.count == 0 || line >= b->lines.count) return b->text.count;
    if (line + 1u < b->lines.count) return b->lines.data[line + 1u] - 1u;
    return b->text.count;
}

u32 text_buf_line_end_incl_nl(const TextBuf* b, u32 line) {
    if (b->lines.count == 0 || line >= b->lines.count) return b->text.count;
    if (line + 1u < b->lines.count) return b->lines.data[line + 1u];
    return b->text.count;
}

u32 text_buf_line_of(const TextBuf* b, u32 offset) {
    if (b->lines.count <= 1u) return 0u;
    u32 lo = 0;
    u32 hi = b->lines.count - 1u;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo + 1u) / 2u;
        if (b->lines.data[mid] <= offset) lo = mid;
        else hi = mid - 1u;
    }
    return lo;
}

void text_buf_pos_of(const TextBuf* b, u32 offset, u32* out_line, u32* out_col) {
    if (offset > b->text.count) offset = b->text.count;
    const u32 line = text_buf_line_of(b, offset);
    u32 p = text_buf_line_start(b, line);
    u32 col = 0;
    while (p < offset) {
        p = text_utf8_next(b->text.data, b->text.count, p);
        ++col;
    }
    if (out_line) *out_line = line;
    if (out_col) *out_col = col;
}

u32 text_buf_offset_of(const TextBuf* b, u32 line, u32 col) {
    const u32 nlines = text_buf_line_count(b);
    if (line >= nlines) line = nlines - 1u;
    u32 p = text_buf_line_start(b, line);
    const u32 end = text_buf_line_end(b, line);
    for (u32 c = 0; c < col && p < end; ++c) {
        p = text_utf8_next(b->text.data, end, p);
    }
    return p;
}

u32 text_buf_first_nonblank(const TextBuf* b, u32 line) {
    u32 p = text_buf_line_start(b, line);
    const u32 end = text_buf_line_end(b, line);
    while (p < end && is_horiz_ws(b->text.data[p])) ++p;
    return p;
}

bool text_buf_sel_range(const TextBuf* b, u32* a, u32* z) {
    const u32 lo = b->anchor < b->cursor ? b->anchor : b->cursor;
    const u32 hi = b->anchor < b->cursor ? b->cursor : b->anchor;
    if (a) *a = lo;
    if (z) *z = hi;
    return lo != hi;
}

bool text_buf_find_matching_bracket(const TextBuf* b, u32 offset, u32* out_match) {
    if (!b->text.data || b->text.count == 0) return false;
    u32 pos = UINT32_MAX;
    char partner = 0;
    bool is_open = false;

    if (offset < b->text.count && bracket_info(b->text.data[offset], &partner, &is_open)) {
        pos = offset;
    } else if (offset > 0 && offset - 1u < b->text.count &&
               bracket_info(b->text.data[offset - 1u], &partner, &is_open)) {
        pos = offset - 1u;
    } else {
        return false;
    }

    const char ch = b->text.data[pos];
    u32 depth = 1u;
    if (is_open) {
        const u32 limit = (b->text.count - (pos + 1u) > MAX_BRACKET_SCAN) ? (pos + 1u + MAX_BRACKET_SCAN) : b->text.count;
        for (u32 i = pos + 1u; i < limit; ++i) {
            const char c = b->text.data[i];
            if (c == ch) ++depth;
            else if (c == partner) {
                if (--depth == 0) {
                    if (out_match) *out_match = i;
                    return true;
                }
            }
        }
    } else {
        const u32 min_pos = (pos > MAX_BRACKET_SCAN) ? (pos - MAX_BRACKET_SCAN) : 0u;
        for (u32 i = pos; i > min_pos;) {
            --i;
            const char c = b->text.data[i];
            if (c == ch) ++depth;
            else if (c == partner) {
                if (--depth == 0) {
                    if (out_match) *out_match = i;
                    return true;
                }
            }
        }
    }
    return false;
}

// --- UTF-8 & word helpers ---

u32 text_utf8_next(const char* s, u32 len, u32 off) {
    if (off >= len) return len;
    if (!s) return off + 1u;
    const u32 expected = utf8_lead_len((u8)s[off]);
    if (expected > 1u && off + expected <= len) {
        bool valid = true;
        for (u32 k = 1u; k < expected; ++k) {
            if (((u8)s[off + k] & 0xC0u) != 0x80u) {
                valid = false;
                break;
            }
        }
        if (valid) return off + expected;
    }
    return off + 1u;
}

u32 text_utf8_prev(const char* s, u32 len, u32 off) {
    if (off > len) off = len;
    if (off == 0) return 0;
    if (!s) return off - 1u;
    u32 p = off - 1u;
    while (p > 0 && ((u8)s[p] & 0xC0u) == 0x80u && (off - p) < 4u) --p;
    const u32 span = off - p;
    if (span == 1u) return p;
    const u32 expected = utf8_lead_len((u8)s[p]);
    if (expected == span) return p;
    return off - 1u;
}

u32 text_word_left(const TextBuf* b, u32 off) {
    const u32 len = b->text.count;
    if (off > len) off = len;
    if (off == 0 || !b->text.data) return 0u;
    const char* s = b->text.data;

    if (s[off - 1u] == '\n') return off - 1u;

    u32 p = off;
    while (p > 0 && classify_byte(s[p - 1u]) == WC_SPACE) --p;
    if (p == 0 || s[p - 1u] == '\n') return p;

    const WordClass cls = classify_byte(s[p - 1u]);
    while (p > 0) {
        const u32 prev = text_utf8_prev(s, len, p);
        if (classify_byte(s[prev]) != cls) break;
        p = prev;
    }
    return p;
}

u32 text_word_right(const TextBuf* b, u32 off) {
    const u32 len = b->text.count;
    if (off >= len || !b->text.data) return len;
    const char* s = b->text.data;

    if (s[off] == '\n') return off + 1u;

    u32 p = off;
    while (p < len && classify_byte(s[p]) == WC_SPACE) ++p;
    if (p >= len || s[p] == '\n') return p;

    const WordClass cls = classify_byte(s[p]);
    while (p < len && classify_byte(s[p]) == cls) {
        p = text_utf8_next(s, len, p);
    }
    return p;
}

void text_word_bounds(const TextBuf* b, u32 off, u32* out_a, u32* out_b) {
    const u32 len = b->text.count;
    if (off >= len || !b->text.data) {
        if (out_a) *out_a = len;
        if (out_b) *out_b = len;
        return;
    }
    const char* s = b->text.data;
    off = clamp_utf8_boundary(s, len, off);
    const WordClass cls = classify_byte(s[off]);
    if (cls == WC_NEWLINE) {
        if (out_a) *out_a = off;
        if (out_b) *out_b = off;
        return;
    }
    u32 a = off;
    while (a > 0) {
        const u32 prev = text_utf8_prev(s, len, a);
        if (classify_byte(s[prev]) != cls) break;
        a = prev;
    }
    u32 z = text_utf8_next(s, len, off);
    while (z < len && classify_byte(s[z]) == cls) {
        z = text_utf8_next(s, len, z);
    }
    if (out_a) *out_a = a;
    if (out_b) *out_b = z;
}

// --- Low-level undo-recorded editing ---

bool text_buf_replace(TextBuf* b, u32 start, u32 end, const char* ins, u32 ins_len, u8 coalesce) {
    if (start > b->text.count) start = b->text.count;
    if (end > b->text.count) end = b->text.count;
    if (end < start) {
        const u32 tmp = start;
        start = end;
        end = tmp;
    }
    if (ins_len > 0 && !ins) return false;

    const u32 del_len = end - start;
    if (del_len == 0 && ins_len == 0) return true;

    const u64 new_len64 = (u64)b->text.count - (u64)del_len + (u64)ins_len;
    if (new_len64 > (u64)TEXT_BUF_MAX_BYTES) return false;

    // Truncate redo tail if we are editing after an undo.
    if (b->undo_pos < b->undo.count) {
        b->undo.count = b->undo_pos;
        trim_undo_bytes_tail(b);
    }

    const u32 cur_before = b->cursor;
    const u32 anc_before = b->anchor;
    const u64 state_before = b->cur_state_id;

    // Attempt coalescing with the previous undo op.
    if (b->group_depth == 0 && !b->coalesce_broken && coalesce != TEXT_COAL_NONE && b->undo_pos > 0) {
        TextUndoOp& last = b->undo.data[b->undo_pos - 1u];
        if (last.group_id == 0 && last.coalesce == coalesce && last.state_after != b->saved_state_id) {
            if (coalesce == TEXT_COAL_INSERT && del_len == 0 && last.del_len == 0 &&
                ins_len > 0 && ins_len < MAX_COALESCE_STEP && start == last.pos + last.ins_len &&
                last.ins_off + last.ins_len == b->undo_bytes.count &&
                !has_newline(ins, ins_len) &&
                !has_ws_after_word_boundary(b->undo_bytes.data + last.ins_off, last.ins_len, ins, ins_len)) {
                const u32 prev_ub_count = b->undo_bytes.count;
                if (!vec_append(&b->undo_bytes, ins, ins_len)) return false;
                if (!apply_raw_replace(b, start, end, b->undo_bytes.data + prev_ub_count, ins_len)) {
                    b->undo_bytes.count = prev_ub_count;
                    return false;
                }
                b->cursor = start + ins_len;
                b->anchor = b->cursor;
                b->desired_col = UINT32_MAX;
                last.ins_len += ins_len;
                last.cur_after = b->cursor;
                last.anc_after = b->anchor;
                b->cur_state_id = ++b->next_state_id;
                last.state_after = b->cur_state_id;
                ++b->edit_gen;
                return true;
            }
            if (coalesce == TEXT_COAL_DELETE && ins_len == 0 && last.ins_len == 0 &&
                del_len > 0 && del_len < MAX_COALESCE_STEP &&
                last.del_len + del_len <= MAX_COALESCE_DEL_TOTAL &&
                last.del_off + last.del_len == b->undo_bytes.count &&
                !has_newline(b->text.data + start, del_len) &&
                (end == last.pos || start == last.pos)) {
                const u32 prev_ub_count = b->undo_bytes.count;
                if (!vec_reserve(&b->undo_bytes, prev_ub_count + del_len)) return false;
                const bool is_backspace = (end == last.pos);
                if (is_backspace) {
                    if (last.del_len > 0) {
                        memmove(b->undo_bytes.data + last.del_off + del_len,
                                b->undo_bytes.data + last.del_off, last.del_len);
                    }
                    memcpy(b->undo_bytes.data + last.del_off, b->text.data + start, del_len);
                } else {
                    memcpy(b->undo_bytes.data + prev_ub_count, b->text.data + start, del_len);
                }
                b->undo_bytes.count = prev_ub_count + del_len;
                if (!apply_raw_replace(b, start, end, nullptr, 0)) {
                    // Rollback undo_bytes shift on failure.
                    if (is_backspace && last.del_len > 0) {
                        memmove(b->undo_bytes.data + last.del_off,
                                b->undo_bytes.data + last.del_off + del_len, last.del_len);
                    }
                    b->undo_bytes.count = prev_ub_count;
                    return false;
                }
                if (is_backspace) last.pos = start;
                last.del_len += del_len;
                b->cursor = start;
                b->anchor = start;
                b->desired_col = UINT32_MAX;
                last.cur_after = b->cursor;
                last.anc_after = b->anchor;
                b->cur_state_id = ++b->next_state_id;
                last.state_after = b->cur_state_id;
                ++b->edit_gen;
                return true;
            }
        }
    }

    if (b->group_depth == 0) {
        compact_undo_history(b);
    }

    const u32 prev_ub_count = b->undo_bytes.count;
    const u32 del_off = prev_ub_count;
    if (del_len > 0 && !vec_append(&b->undo_bytes, b->text.data + start, del_len)) return false;
    const u32 ins_off = b->undo_bytes.count;
    if (ins_len > 0 && !vec_append(&b->undo_bytes, ins, ins_len)) {
        b->undo_bytes.count = prev_ub_count;
        return false;
    }

    const char* safe_ins = ins_len > 0 ? (b->undo_bytes.data + ins_off) : nullptr;
    if (!apply_raw_replace(b, start, end, safe_ins, ins_len)) {
        b->undo_bytes.count = prev_ub_count;
        return false;
    }

    b->cursor = start + ins_len;
    b->anchor = b->cursor;
    b->desired_col = UINT32_MAX;
    const u64 state_after = ++b->next_state_id;
    b->cur_state_id = state_after;

    TextUndoOp op = {};
    op.pos = start;
    op.del_off = del_len > 0 ? del_off : 0u;
    op.del_len = del_len;
    op.ins_off = ins_len > 0 ? ins_off : 0u;
    op.ins_len = ins_len;
    op.cur_before = cur_before;
    op.anc_before = anc_before;
    op.cur_after = b->cursor;
    op.anc_after = b->anchor;
    op.group_id = (b->group_depth > 0) ? b->cur_group_id : 0u;
    op.state_before = state_before;
    op.state_after = state_after;
    op.coalesce = (b->group_depth > 0) ? (u8)TEXT_COAL_NONE : coalesce;

    if (!vec_push(&b->undo, op)) {
        // Buffer already mutated; clear history so undo state doesn't desync.
        b->undo.count = 0;
        b->undo_bytes.count = 0;
        b->undo_pos = 0;
    } else {
        b->undo_pos = b->undo.count;
    }
    b->coalesce_broken = (coalesce == TEXT_COAL_NONE) || (b->group_depth > 0);
    ++b->edit_gen;
    return true;
}

void text_buf_begin_group(TextBuf* b) {
    if (b->group_depth == 0) {
        ++b->next_group_id;
        if (b->next_group_id == 0) b->next_group_id = 1u;
        b->cur_group_id = b->next_group_id;
    }
    ++b->group_depth;
}

void text_buf_end_group(TextBuf* b) {
    if (b->group_depth == 0) return;
    --b->group_depth;
    if (b->group_depth == 0) {
        if (b->undo_pos > 0 && b->undo.data[b->undo_pos - 1u].group_id == b->cur_group_id) {
            TextUndoOp& last = b->undo.data[b->undo_pos - 1u];
            last.cur_after = b->cursor;
            last.anc_after = b->anchor;
        }
        b->cur_group_id = 0;
        b->coalesce_broken = true;
    }
}

void text_buf_break_coalesce(TextBuf* b) { b->coalesce_broken = true; }

bool text_buf_undo(TextBuf* b) {
    if (b->undo_pos == 0) return false;
    const u32 gid = b->undo.data[b->undo_pos - 1u].group_id;
    bool did_any = false;
    while (b->undo_pos > 0) {
        const TextUndoOp op = b->undo.data[b->undo_pos - 1u];
        if (did_any && (gid == 0 || op.group_id != gid)) break;
        const char* del_ptr = op.del_len > 0 ? (b->undo_bytes.data + op.del_off) : nullptr;
        if (!apply_raw_replace(b, op.pos, op.pos + op.ins_len, del_ptr, op.del_len)) return did_any;
        --b->undo_pos;
        b->cursor = op.cur_before;
        b->anchor = op.anc_before;
        b->cur_state_id = op.state_before;
        ++b->edit_gen;
        did_any = true;
        if (gid == 0) break;
    }
    b->desired_col = UINT32_MAX;
    b->coalesce_broken = true;
    return did_any;
}

bool text_buf_redo(TextBuf* b) {
    if (b->undo_pos >= b->undo.count) return false;
    const u32 gid = b->undo.data[b->undo_pos].group_id;
    bool did_any = false;
    while (b->undo_pos < b->undo.count) {
        const TextUndoOp op = b->undo.data[b->undo_pos];
        if (did_any && (gid == 0 || op.group_id != gid)) break;
        const char* ins_ptr = op.ins_len > 0 ? (b->undo_bytes.data + op.ins_off) : nullptr;
        if (!apply_raw_replace(b, op.pos, op.pos + op.del_len, ins_ptr, op.ins_len)) return did_any;
        ++b->undo_pos;
        b->cursor = op.cur_after;
        b->anchor = op.anc_after;
        b->cur_state_id = op.state_after;
        ++b->edit_gen;
        did_any = true;
        if (gid == 0) break;
    }
    b->desired_col = UINT32_MAX;
    b->coalesce_broken = true;
    return did_any;
}

// --- Navigation & selection ---

void text_buf_set_cursor(TextBuf* b, u32 offset, bool extend_sel) {
    offset = clamp_utf8_boundary(b->text.data, b->text.count, offset);
    b->cursor = offset;
    if (!extend_sel) b->anchor = offset;
    b->desired_col = UINT32_MAX;
    b->coalesce_broken = true;
}

void text_buf_goto_line(TextBuf* b, u32 one_based_line) {
    u32 line = one_based_line > 0 ? (one_based_line - 1u) : 0u;
    const u32 nlines = text_buf_line_count(b);
    if (line >= nlines) line = nlines - 1u;
    text_buf_set_cursor(b, text_buf_line_start(b, line), false);
}

void text_buf_move_left(TextBuf* b, bool extend_sel) {
    if (!extend_sel && b->anchor != b->cursor) {
        u32 a = 0, z = 0;
        text_buf_sel_range(b, &a, &z);
        text_buf_set_cursor(b, a, false);
        return;
    }
    const u32 prev = text_utf8_prev(b->text.data, b->text.count, b->cursor);
    text_buf_set_cursor(b, prev, extend_sel);
}

void text_buf_move_right(TextBuf* b, bool extend_sel) {
    if (!extend_sel && b->anchor != b->cursor) {
        u32 a = 0, z = 0;
        text_buf_sel_range(b, &a, &z);
        text_buf_set_cursor(b, z, false);
        return;
    }
    const u32 next = text_utf8_next(b->text.data, b->text.count, b->cursor);
    text_buf_set_cursor(b, next, extend_sel);
}

void text_buf_move_up(TextBuf* b, bool extend_sel) { move_vertical_step(b, -1, extend_sel, true); }

void text_buf_move_down(TextBuf* b, bool extend_sel) { move_vertical_step(b, 1, extend_sel, true); }

void text_buf_move_word_left(TextBuf* b, bool extend_sel) {
    text_buf_set_cursor(b, text_word_left(b, b->cursor), extend_sel);
}

void text_buf_move_word_right(TextBuf* b, bool extend_sel) {
    text_buf_set_cursor(b, text_word_right(b, b->cursor), extend_sel);
}

void text_buf_move_home(TextBuf* b, bool extend_sel) {
    const u32 line = text_buf_line_of(b, b->cursor);
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);
    const u32 target = (b->cursor == fn && fn > ls) ? ls : fn;
    text_buf_set_cursor(b, target, extend_sel);
}

void text_buf_move_end(TextBuf* b, bool extend_sel) {
    const u32 line = text_buf_line_of(b, b->cursor);
    text_buf_set_cursor(b, text_buf_line_end(b, line), extend_sel);
}

void text_buf_move_doc_start(TextBuf* b, bool extend_sel) { text_buf_set_cursor(b, 0u, extend_sel); }

void text_buf_move_doc_end(TextBuf* b, bool extend_sel) { text_buf_set_cursor(b, b->text.count, extend_sel); }

void text_buf_move_page(TextBuf* b, i32 delta_lines, bool extend_sel) {
    move_vertical_step(b, delta_lines, extend_sel, false);
}

void text_buf_select_all(TextBuf* b) {
    b->anchor = 0u;
    b->cursor = b->text.count;
    b->desired_col = UINT32_MAX;
    b->coalesce_broken = true;
}

void text_buf_select_word(TextBuf* b, u32 offset) {
    u32 a = 0, z = 0;
    text_word_bounds(b, offset, &a, &z);
    b->anchor = a;
    b->cursor = z;
    b->desired_col = UINT32_MAX;
    b->coalesce_broken = true;
}

void text_buf_select_line(TextBuf* b, u32 line) {
    const u32 nlines = text_buf_line_count(b);
    if (line >= nlines) line = nlines - 1u;
    b->anchor = text_buf_line_start(b, line);
    b->cursor = text_buf_line_end_incl_nl(b, line);
    b->desired_col = UINT32_MAX;
    b->coalesce_broken = true;
}

// --- VS Code-style editing commands ---

bool text_buf_insert_text(TextBuf* b, const char* s, u32 len, u8 coalesce) {
    if (len > 0 && !s) return false;
    u32 a = 0, z = 0;
    const bool had_sel = text_buf_sel_range(b, &a, &z);
    if (len > 0 && memchr(s, '\r', len) != nullptr) {
        Vec<char> norm = {};
        if (!normalize_newlines(s, len, &norm)) {
            vec_free(&norm);
            return false;
        }
        const bool ok = text_buf_replace(b, a, z, norm.data, norm.count, TEXT_COAL_NONE);
        vec_free(&norm);
        return ok;
    }
    return text_buf_replace(b, a, z, s, len, had_sel ? (u8)TEXT_COAL_NONE : coalesce);
}

bool text_buf_insert_newline(TextBuf* b) {
    u32 a = 0, z = 0;
    text_buf_sel_range(b, &a, &z);
    const u32 line = text_buf_line_of(b, a);
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);
    const u32 indent_end = fn < a ? fn : a;
    const u32 indent_len = indent_end - ls;

    char stack_buf[256];
    if (indent_len + 1u <= sizeof(stack_buf)) {
        stack_buf[0] = '\n';
        if (indent_len > 0) memcpy(stack_buf + 1u, b->text.data + ls, indent_len);
        return text_buf_replace(b, a, z, stack_buf, indent_len + 1u, TEXT_COAL_NONE);
    }

    Vec<char> tmp = {};
    if (!vec_reserve(&tmp, indent_len + 1u)) return false;
    tmp.data[0] = '\n';
    memcpy(tmp.data + 1u, b->text.data + ls, indent_len);
    tmp.count = indent_len + 1u;
    const bool ok = text_buf_replace(b, a, z, tmp.data, tmp.count, TEXT_COAL_NONE);
    vec_free(&tmp);
    return ok;
}

bool text_buf_backspace(TextBuf* b) {
    u32 a = 0, z = 0;
    if (text_buf_sel_range(b, &a, &z)) {
        return text_buf_replace(b, a, z, nullptr, 0, TEXT_COAL_NONE);
    }
    if (b->cursor == 0) return false;
    const u32 prev = text_utf8_prev(b->text.data, b->text.count, b->cursor);
    return text_buf_replace(b, prev, b->cursor, nullptr, 0, TEXT_COAL_DELETE);
}

bool text_buf_delete(TextBuf* b) {
    u32 a = 0, z = 0;
    if (text_buf_sel_range(b, &a, &z)) {
        return text_buf_replace(b, a, z, nullptr, 0, TEXT_COAL_NONE);
    }
    if (b->cursor >= b->text.count) return false;
    const u32 next = text_utf8_next(b->text.data, b->text.count, b->cursor);
    return text_buf_replace(b, b->cursor, next, nullptr, 0, TEXT_COAL_DELETE);
}

bool text_buf_delete_word_left(TextBuf* b) {
    u32 a = 0, z = 0;
    if (text_buf_sel_range(b, &a, &z)) {
        return text_buf_replace(b, a, z, nullptr, 0, TEXT_COAL_NONE);
    }
    if (b->cursor == 0) return false;
    const u32 prev = text_word_left(b, b->cursor);
    return text_buf_replace(b, prev, b->cursor, nullptr, 0, TEXT_COAL_NONE);
}

bool text_buf_delete_word_right(TextBuf* b) {
    u32 a = 0, z = 0;
    if (text_buf_sel_range(b, &a, &z)) {
        return text_buf_replace(b, a, z, nullptr, 0, TEXT_COAL_NONE);
    }
    if (b->cursor >= b->text.count) return false;
    const u32 next = text_word_right(b, b->cursor);
    return text_buf_replace(b, b->cursor, next, nullptr, 0, TEXT_COAL_NONE);
}

bool text_buf_indent(TextBuf* b, bool dedent) {
    const u32 tw = b->tab_width ? b->tab_width : 4u;
    u32 a = 0, z = 0;
    const bool has_sel = text_buf_sel_range(b, &a, &z);
    const u32 la = text_buf_line_of(b, a);
    const u32 lz = text_buf_line_of(b, z);

    // Single cursor or partial single-line selection with Tab: insert spaces to next tab stop.
    const bool whole_single_line =
        has_sel && la == lz && a == text_buf_line_start(b, la) && z == text_buf_line_end(b, la);
    if (!dedent && (!has_sel || (la == lz && !whole_single_line))) {
        const u32 vcol = visual_col_at(b, a);
        const u32 nspaces = tw - (vcol % tw);
        char stack_spaces[64];
        if (nspaces <= sizeof(stack_spaces)) {
            memset(stack_spaces, ' ', nspaces);
            return text_buf_replace(b, a, z, stack_spaces, nspaces, TEXT_COAL_NONE);
        }
        Vec<char> tmp = {};
        if (!vec_reserve(&tmp, nspaces)) return false;
        memset(tmp.data, ' ', nspaces);
        tmp.count = nspaces;
        const bool ok = text_buf_replace(b, a, z, tmp.data, tmp.count, TEXT_COAL_NONE);
        vec_free(&tmp);
        return ok;
    }

    u32 l0 = 0, l1 = 0;
    selected_line_range(b, &l0, &l1);

    u32 anc = b->anchor;
    u32 cur = b->cursor;
    const bool anc_is_start = has_sel && anc < cur;
    const bool cur_is_start = has_sel && cur < anc;

    char stack_spaces[64];
    Vec<char> dyn_spaces = {};
    const char* indent_str = nullptr;
    if (!dedent) {
        if (tw <= sizeof(stack_spaces)) {
            memset(stack_spaces, ' ', tw);
            indent_str = stack_spaces;
        } else {
            if (!vec_reserve(&dyn_spaces, tw)) return false;
            memset(dyn_spaces.data, ' ', tw);
            dyn_spaces.count = tw;
            indent_str = dyn_spaces.data;
        }
    }

    bool changed = false;
    text_buf_begin_group(b);
    for (u32 idx = l1 + 1u; idx > l0; --idx) {
        const u32 l = idx - 1u;
        const u32 ls = text_buf_line_start(b, l);
        const u32 le = text_buf_line_end(b, l);
        if (!dedent) {
            if (!text_buf_replace(b, ls, ls, indent_str, tw, TEXT_COAL_NONE)) break;
            anc = adjust_offset_after_edit(anc, ls, 0u, tw, anc_is_start);
            cur = adjust_offset_after_edit(cur, ls, 0u, tw, cur_is_start);
            changed = true;
        } else {
            u32 rem = 0;
            if (ls < le && b->text.data[ls] == '\t') {
                rem = 1u;
            } else {
                while (ls + rem < le && rem < tw && b->text.data[ls + rem] == ' ') ++rem;
            }
            if (rem > 0) {
                if (!text_buf_replace(b, ls, ls + rem, nullptr, 0u, TEXT_COAL_NONE)) break;
                anc = adjust_offset_after_edit(anc, ls, rem, 0u, false);
                cur = adjust_offset_after_edit(cur, ls, rem, 0u, false);
                changed = true;
            }
        }
    }
    if (changed) {
        b->anchor = anc;
        b->cursor = cur;
        b->desired_col = UINT32_MAX;
    }
    text_buf_end_group(b);
    vec_free(&dyn_spaces);
    return changed;
}

bool text_buf_move_lines(TextBuf* b, i32 dir) {
    if (dir == 0) return false;
    u32 l0 = 0, l1 = 0;
    selected_line_range(b, &l0, &l1);
    const u32 nlines = text_buf_line_count(b);

    u32 range_start = 0, range_end = 0;
    u32 part_a_start = 0, part_a_len = 0;
    u32 part_b_start = 0, part_b_len = 0;
    i64 cursor_shift = 0;

    if (dir < 0) {
        if (l0 == 0) return false;
        range_start = text_buf_line_start(b, l0 - 1u);
        range_end = text_buf_line_end(b, l1);
        part_a_start = range_start;
        part_a_len = text_buf_line_end(b, l0 - 1u) - part_a_start;
        part_b_start = text_buf_line_start(b, l0);
        part_b_len = range_end - part_b_start;
        cursor_shift = -((i64)part_a_len + 1);
    } else {
        if (l1 + 1u >= nlines) return false;
        range_start = text_buf_line_start(b, l0);
        range_end = text_buf_line_end(b, l1 + 1u);
        part_a_start = range_start;
        part_a_len = text_buf_line_end(b, l1) - part_a_start;
        part_b_start = text_buf_line_start(b, l1 + 1u);
        part_b_len = range_end - part_b_start;
        cursor_shift = (i64)part_b_len + 1;
    }

    const u32 total_len = range_end - range_start;
    Vec<char> swapped = {};
    if (!vec_reserve(&swapped, total_len)) return false;
    if (part_b_len > 0) memcpy(swapped.data, b->text.data + part_b_start, part_b_len);
    swapped.data[part_b_len] = '\n';
    if (part_a_len > 0) memcpy(swapped.data + part_b_len + 1u, b->text.data + part_a_start, part_a_len);
    swapped.count = total_len;

    const u32 orig_anc = b->anchor;
    const u32 orig_cur = b->cursor;

    text_buf_begin_group(b);
    const bool ok = text_buf_replace(b, range_start, range_end, swapped.data, swapped.count, TEXT_COAL_NONE);
    if (ok) {
        const i64 new_anc = (i64)orig_anc + cursor_shift;
        const i64 new_cur = (i64)orig_cur + cursor_shift;
        b->anchor = (new_anc < 0) ? 0u : ((u64)new_anc > b->text.count ? b->text.count : (u32)new_anc);
        b->cursor = (new_cur < 0) ? 0u : ((u64)new_cur > b->text.count ? b->text.count : (u32)new_cur);
        b->desired_col = UINT32_MAX;
    }
    text_buf_end_group(b);
    vec_free(&swapped);
    return ok;
}

bool text_buf_delete_lines(TextBuf* b) {
    u32 l0 = 0, l1 = 0;
    selected_line_range(b, &l0, &l1);
    const u32 nlines = text_buf_line_count(b);

    u32 del_start = text_buf_line_start(b, l0);
    const u32 del_end = text_buf_line_end_incl_nl(b, l1);
    if (l1 == nlines - 1u && l0 > 0) {
        --del_start; // Also remove preceding '\n'.
    }
    if (del_start == del_end) return false;

    u32 orig_line = 0, orig_col = 0;
    text_buf_pos_of(b, b->cursor, &orig_line, &orig_col);

    text_buf_begin_group(b);
    const bool ok = text_buf_replace(b, del_start, del_end, nullptr, 0u, TEXT_COAL_NONE);
    if (ok) {
        const u32 new_nlines = text_buf_line_count(b);
        const u32 target_line = l0 < new_nlines ? l0 : (new_nlines - 1u);
        const u32 target_off = text_buf_offset_of(b, target_line, orig_col);
        b->cursor = target_off;
        b->anchor = target_off;
        b->desired_col = UINT32_MAX;
    }
    text_buf_end_group(b);
    return ok;
}

bool text_buf_insert_line_below(TextBuf* b) {
    const u32 line = text_buf_line_of(b, b->cursor);
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);
    const u32 le = text_buf_line_end(b, line);
    const u32 indent_len = fn - ls;

    char stack_buf[256];
    if (indent_len + 1u <= sizeof(stack_buf)) {
        stack_buf[0] = '\n';
        if (indent_len > 0) memcpy(stack_buf + 1u, b->text.data + ls, indent_len);
        return text_buf_replace(b, le, le, stack_buf, indent_len + 1u, TEXT_COAL_NONE);
    }

    Vec<char> tmp = {};
    if (!vec_reserve(&tmp, indent_len + 1u)) return false;
    tmp.data[0] = '\n';
    memcpy(tmp.data + 1u, b->text.data + ls, indent_len);
    tmp.count = indent_len + 1u;
    const bool ok = text_buf_replace(b, le, le, tmp.data, tmp.count, TEXT_COAL_NONE);
    vec_free(&tmp);
    return ok;
}

bool text_buf_insert_line_above(TextBuf* b) {
    const u32 line = text_buf_line_of(b, b->cursor);
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);
    const u32 indent_len = fn - ls;

    text_buf_begin_group(b);
    bool ok = false;
    char stack_buf[256];
    if (indent_len + 1u <= sizeof(stack_buf)) {
        if (indent_len > 0) memcpy(stack_buf, b->text.data + ls, indent_len);
        stack_buf[indent_len] = '\n';
        ok = text_buf_replace(b, ls, ls, stack_buf, indent_len + 1u, TEXT_COAL_NONE);
    } else {
        Vec<char> tmp = {};
        if (vec_reserve(&tmp, indent_len + 1u)) {
            memcpy(tmp.data, b->text.data + ls, indent_len);
            tmp.data[indent_len] = '\n';
            tmp.count = indent_len + 1u;
            ok = text_buf_replace(b, ls, ls, tmp.data, tmp.count, TEXT_COAL_NONE);
        }
        vec_free(&tmp);
    }
    if (ok) {
        b->cursor = ls + indent_len;
        b->anchor = b->cursor;
        b->desired_col = UINT32_MAX;
    }
    text_buf_end_group(b);
    return ok;
}

bool text_buf_toggle_comment(TextBuf* b, const char* prefix) {
    if (!prefix || !prefix[0]) return false;
    const u32 plen = (u32)strlen(prefix);
    u32 trimmed_len = plen;
    while (trimmed_len > 0 && prefix[trimmed_len - 1u] == ' ') --trimmed_len;
    if (trimmed_len == 0) return false;

    u32 l0 = 0, l1 = 0;
    selected_line_range(b, &l0, &l1);

    u32 non_empty = 0;
    bool all_commented = true;
    u32 min_indent = UINT32_MAX;

    for (u32 l = l0; l <= l1; ++l) {
        const u32 ls = text_buf_line_start(b, l);
        const u32 le = text_buf_line_end(b, l);
        const u32 fn = text_buf_first_nonblank(b, l);
        if (fn == le) continue; // blank line
        ++non_empty;
        const u32 indent = fn - ls;
        if (indent < min_indent) min_indent = indent;
        if (le - fn < trimmed_len || memcmp(b->text.data + fn, prefix, trimmed_len) != 0) {
            all_commented = false;
        }
    }

    u32 anc = b->anchor;
    u32 cur = b->cursor;
    const bool has_sel = (anc != cur);
    const bool anc_is_start = has_sel && anc < cur;
    const bool cur_is_start = has_sel && cur < anc;

    // Single blank line: insert comment prefix at line start.
    if (non_empty == 0) {
        if (l0 != l1) return false;
        const u32 ls = text_buf_line_start(b, l0);
        text_buf_begin_group(b);
        const bool ok = text_buf_replace(b, ls, ls, prefix, plen, TEXT_COAL_NONE);
        if (ok) {
            anc = adjust_offset_after_edit(anc, ls, 0u, plen, anc_is_start);
            cur = adjust_offset_after_edit(cur, ls, 0u, plen, cur_is_start);
            b->anchor = anc;
            b->cursor = cur;
            b->desired_col = UINT32_MAX;
        }
        text_buf_end_group(b);
        return ok;
    }

    bool changed = false;
    text_buf_begin_group(b);
    for (u32 idx = l1 + 1u; idx > l0; --idx) {
        const u32 l = idx - 1u;
        const u32 ls = text_buf_line_start(b, l);
        const u32 le = text_buf_line_end(b, l);
        const u32 fn = text_buf_first_nonblank(b, l);
        if (fn == le) continue;
        if (all_commented) {
            u32 rem = trimmed_len;
            if (fn + rem < le && b->text.data[fn + rem] == ' ') ++rem;
            if (!text_buf_replace(b, fn, fn + rem, nullptr, 0u, TEXT_COAL_NONE)) break;
            anc = adjust_offset_after_edit(anc, fn, rem, 0u, false);
            cur = adjust_offset_after_edit(cur, fn, rem, 0u, false);
            changed = true;
        } else {
            const u32 ins_pos = ls + min_indent;
            if (!text_buf_replace(b, ins_pos, ins_pos, prefix, plen, TEXT_COAL_NONE)) break;
            anc = adjust_offset_after_edit(anc, ins_pos, 0u, plen, anc_is_start);
            cur = adjust_offset_after_edit(cur, ins_pos, 0u, plen, cur_is_start);
            changed = true;
        }
    }
    if (changed) {
        b->anchor = anc;
        b->cursor = cur;
        b->desired_col = UINT32_MAX;
    }
    text_buf_end_group(b);
    return changed;
}

// --- Clipboard helpers ---

bool text_buf_copy_text(const TextBuf* b, Vec<char>* out, bool* out_whole_line) {
    out->count = 0;
    u32 a = 0, z = 0;
    if (text_buf_sel_range(b, &a, &z)) {
        if (out_whole_line) *out_whole_line = false;
        if (!vec_append(out, b->text.data + a, z - a)) return false;
        return ensure_out_nul(out);
    }
    if (out_whole_line) *out_whole_line = true;
    const u32 line = text_buf_line_of(b, b->cursor);
    const u32 ls = text_buf_line_start(b, line);
    const u32 le = text_buf_line_end(b, line);
    if (!vec_reserve(out, (le - ls) + 2u)) return false;
    if (le > ls && !vec_append(out, b->text.data + ls, le - ls)) return false;
    if (!vec_push(out, '\n')) return false;
    return ensure_out_nul(out);
}

bool text_buf_cut_text(TextBuf* b, Vec<char>* out, bool* out_whole_line) {
    bool whole = false;
    if (!text_buf_copy_text(b, out, &whole)) return false;
    if (out_whole_line) *out_whole_line = whole;
    if (!whole) {
        u32 a = 0, z = 0;
        text_buf_sel_range(b, &a, &z);
        return text_buf_replace(b, a, z, nullptr, 0u, TEXT_COAL_NONE);
    }
    if (b->text.count == 0) return true;
    return text_buf_delete_lines(b);
}

bool text_buf_paste_text(TextBuf* b, const char* s, u32 len, bool whole_line) {
    if (len > 0 && !s) return false;
    Vec<char> norm = {};
    const char* data = s;
    u32 data_len = len;
    if (len > 0 && memchr(s, '\r', len) != nullptr) {
        if (!normalize_newlines(s, len, &norm)) {
            vec_free(&norm);
            return false;
        }
        data = norm.data;
        data_len = norm.count;
    }

    u32 a = 0, z = 0;
    const bool has_sel = text_buf_sel_range(b, &a, &z);
    if (whole_line && !has_sel) {
        if (data_len == 0 || data[data_len - 1u] != '\n') {
            if (norm.count == 0 && data_len > 0) {
                if (!vec_append(&norm, data, data_len)) {
                    vec_free(&norm);
                    return false;
                }
            }
            if (!vec_push(&norm, '\n')) {
                vec_free(&norm);
                return false;
            }
            data = norm.data;
            data_len = norm.count;
        }
        const u32 line = text_buf_line_of(b, b->cursor);
        const u32 ls = text_buf_line_start(b, line);
        const u32 orig_cur = b->cursor;
        text_buf_begin_group(b);
        const bool ok = text_buf_replace(b, ls, ls, data, data_len, TEXT_COAL_NONE);
        if (ok) {
            b->cursor = orig_cur + data_len;
            b->anchor = b->cursor;
            b->desired_col = UINT32_MAX;
        }
        text_buf_end_group(b);
        vec_free(&norm);
        return ok;
    }

    const bool ok = text_buf_replace(b, a, z, data, data_len, TEXT_COAL_NONE);
    vec_free(&norm);
    return ok;
}

// --- Search & replace ---

void text_search_free(TextSearch* s) {
    vec_free(&s->matches);
    *s = {};
    s->current = -1;
}

void text_search_run(TextSearch* s, const TextBuf* b, const char* query, bool case_sensitive, bool whole_word) {
    s->matches.count = 0;
    s->current = -1;
    s->case_sensitive = case_sensitive;
    s->whole_word = whole_word;
    s->buf_gen = b->edit_gen;

    if (!query || !query[0]) {
        s->query[0] = '\0';
        return;
    }

    const size_t raw_qlen = strlen(query);
    const u32 qlen = raw_qlen < sizeof(s->query) - 1u ? (u32)raw_qlen : (u32)(sizeof(s->query) - 1u);
    memcpy(s->query, query, qlen);
    s->query[qlen] = '\0';

    if (qlen == 0 || qlen > b->text.count || !b->text.data) return;

    const char* text = b->text.data;
    const u32 len = b->text.count;
    const u32 last_start = len - qlen;
    const char q0_cs = s->query[0];
    const char q0_ci = ascii_lower(q0_cs);

    u32 i = 0;
    while (i <= last_start) {
        if (case_sensitive) {
            const char* hit = (const char*)memchr(text + i, q0_cs, (size_t)(last_start - i + 1u));
            if (!hit) break;
            i = (u32)(hit - text);
        } else {
            if (ascii_lower(text[i]) != q0_ci) {
                ++i;
                continue;
            }
        }

        if (match_at(text, i, s->query, qlen, case_sensitive) &&
            (!whole_word || check_whole_word(text, len, i, s->query, qlen))) {
            if (!vec_push(&s->matches, TextMatch{ i, qlen })) break;
            i += qlen;
        } else {
            ++i;
        }
    }

    if (s->matches.count > 0) {
        u32 a = 0, z = 0;
        text_buf_sel_range(b, &a, &z);
        s->current = 0;
        for (u32 idx = 0; idx < s->matches.count; ++idx) {
            if (s->matches.data[idx].start >= a) {
                s->current = (i32)idx;
                break;
            }
        }
    }
}

bool text_search_step(TextSearch* s, TextBuf* b, bool forward) {
    if (s->buf_gen != b->edit_gen) {
        char qcopy[sizeof(s->query)];
        memcpy(qcopy, s->query, sizeof(qcopy));
        text_search_run(s, b, qcopy, s->case_sensitive, s->whole_word);
    }
    if (s->matches.count == 0) {
        s->current = -1;
        return false;
    }

    u32 a = 0, z = 0;
    text_buf_sel_range(b, &a, &z);
    u32 idx = 0;

    if (forward) {
        bool found = false;
        for (u32 i = 0; i < s->matches.count; ++i) {
            if (s->matches.data[i].start >= z) {
                idx = i;
                found = true;
                break;
            }
        }
        if (!found) idx = 0u;
    } else {
        bool found = false;
        for (u32 i = s->matches.count; i > 0; --i) {
            if (s->matches.data[i - 1u].start < a) {
                idx = i - 1u;
                found = true;
                break;
            }
        }
        if (!found) idx = s->matches.count - 1u;
    }

    const TextMatch m = s->matches.data[idx];
    s->current = (i32)idx;
    b->anchor = m.start;
    b->cursor = m.start + m.len;
    b->desired_col = UINT32_MAX;
    b->coalesce_broken = true;
    return true;
}

bool text_search_replace_one(TextSearch* s, TextBuf* b, const char* repl, u32 repl_len) {
    if (repl_len > 0 && !repl) return false;
    if (s->buf_gen != b->edit_gen) {
        char qcopy[sizeof(s->query)];
        memcpy(qcopy, s->query, sizeof(qcopy));
        text_search_run(s, b, qcopy, s->case_sensitive, s->whole_word);
    }
    if (s->matches.count == 0) return false;

    u32 a = 0, z = 0;
    const bool has_sel = text_buf_sel_range(b, &a, &z);
    i32 target_idx = -1;

    if (has_sel) {
        if (s->current >= 0 && (u32)s->current < s->matches.count) {
            const TextMatch m = s->matches.data[s->current];
            if (m.start == a && m.start + m.len == z) target_idx = s->current;
        }
        if (target_idx < 0) {
            for (u32 i = 0; i < s->matches.count; ++i) {
                const TextMatch m = s->matches.data[i];
                if (m.start == a && m.start + m.len == z) {
                    target_idx = (i32)i;
                    break;
                }
            }
        }
    }
    if (target_idx < 0) {
        if (s->current >= 0 && (u32)s->current < s->matches.count) target_idx = s->current;
        else target_idx = 0;
    }

    const TextMatch m = s->matches.data[target_idx];
    Vec<char> norm = {};
    const char* ins = repl;
    u32 ins_len = repl_len;
    if (repl_len > 0 && memchr(repl, '\r', repl_len) != nullptr) {
        if (!normalize_newlines(repl, repl_len, &norm)) {
            vec_free(&norm);
            return false;
        }
        ins = norm.data;
        ins_len = norm.count;
    }

    const bool ok = text_buf_replace(b, m.start, m.start + m.len, ins, ins_len, TEXT_COAL_NONE);
    vec_free(&norm);
    if (!ok) return false;

    const u32 after_pos = m.start + ins_len;
    char qcopy[sizeof(s->query)];
    memcpy(qcopy, s->query, sizeof(qcopy));
    text_search_run(s, b, qcopy, s->case_sensitive, s->whole_word);

    if (s->matches.count > 0) {
        u32 next_idx = 0;
        for (u32 i = 0; i < s->matches.count; ++i) {
            if (s->matches.data[i].start >= after_pos) {
                next_idx = i;
                break;
            }
        }
        const TextMatch nm = s->matches.data[next_idx];
        s->current = (i32)next_idx;
        b->anchor = nm.start;
        b->cursor = nm.start + nm.len;
        b->desired_col = UINT32_MAX;
        b->coalesce_broken = true;
    }
    return true;
}

u32 text_search_replace_all(TextSearch* s, TextBuf* b, const char* repl, u32 repl_len) {
    if (repl_len > 0 && !repl) return 0u;
    if (s->buf_gen != b->edit_gen) {
        char qcopy[sizeof(s->query)];
        memcpy(qcopy, s->query, sizeof(qcopy));
        text_search_run(s, b, qcopy, s->case_sensitive, s->whole_word);
    }
    if (s->matches.count == 0) return 0u;

    Vec<char> norm = {};
    const char* ins = repl;
    u32 ins_len = repl_len;
    if (repl_len > 0 && memchr(repl, '\r', repl_len) != nullptr) {
        if (!normalize_newlines(repl, repl_len, &norm)) {
            vec_free(&norm);
            return 0u;
        }
        ins = norm.data;
        ins_len = norm.count;
    }

    i64 total_delta = 0;
    for (u32 i = 0; i < s->matches.count; ++i) {
        total_delta += (i64)ins_len - (i64)s->matches.data[i].len;
    }
    if ((i64)b->text.count + total_delta > (i64)TEXT_BUF_MAX_BYTES) {
        vec_free(&norm);
        return 0u;
    }

    u32 replaced = 0;
    text_buf_begin_group(b);
    for (u32 i = s->matches.count; i > 0; --i) {
        const TextMatch m = s->matches.data[i - 1u];
        if (!text_buf_replace(b, m.start, m.start + m.len, ins, ins_len, TEXT_COAL_NONE)) break;
        ++replaced;
    }
    text_buf_end_group(b);
    vec_free(&norm);

    char qcopy[sizeof(s->query)];
    memcpy(qcopy, s->query, sizeof(qcopy));
    text_search_run(s, b, qcopy, s->case_sensitive, s->whole_word);
    return replaced;
}
