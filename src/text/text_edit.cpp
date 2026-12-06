// Pure UTF-8 text buffer, selection, undo/redo, VS Code-style editing operations, and search/replace.
#include "text/text_edit.h"
#include "text/highlight.h"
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

// --- Smart language-aware auto-indent helpers ---

constexpr u32 MAX_INDENT_SCAN_LINES = 256u;

enum IndentKind : u8 {
    IND_PLAIN = 0,
    IND_BRACE = 1,
    IND_COLON = 2,
};

struct OpenTok {
    u32 off;
    u32 line;
    u32 stmt_line;
    char ch;
};

struct LineScan {
    u32 stmt_line;
    u32 ctrl_start_line;
    u32 line_unclosed;
    u32 block_comment_line;
    bool started_in_block_comment;
    bool ended_in_block_comment;
    bool in_ml_string;
    bool in_line_comment;
    bool closed_block_comment;
    bool is_preproc;
    bool has_trailing_bs;
    bool has_code;
    bool last_opener_at_end;
    char last_sig;
    char prev_sig;
    char last_unmatched_closer;
    u32 matched_opener_off;
    u32 matched_opener_stmt_line;
    bool has_matched_opener;
};

IndentKind indent_kind_for(u8 hl_lang) {
    switch (hl_lang) {
        case HL_C:
        case HL_JS:
        case HL_TS:
        case HL_JSON:
        case HL_RUST:
        case HL_GO:
        case HL_JAVA:
        case HL_CSHARP:
        case HL_CSS:
        case HL_POWERSHELL:
            return IND_BRACE;
        case HL_PYTHON:
        case HL_YAML:
            return IND_COLON;
        default:
            return IND_PLAIN;
    }
}

bool supports_unbraced_ctrl(u8 hl_lang) {
    return hl_lang == HL_C || hl_lang == HL_JS || hl_lang == HL_TS ||
           hl_lang == HL_JAVA || hl_lang == HL_CSHARP;
}

bool has_slash_comments(u8 hl_lang) {
    return hl_lang == HL_C || hl_lang == HL_JS || hl_lang == HL_TS ||
           hl_lang == HL_JSON || hl_lang == HL_RUST || hl_lang == HL_GO ||
           hl_lang == HL_JAVA || hl_lang == HL_CSHARP || hl_lang == HL_CSS;
}

bool has_hash_comments(u8 hl_lang) {
    return hl_lang == HL_PYTHON || hl_lang == HL_YAML || hl_lang == HL_POWERSHELL;
}

bool is_ident_byte(char ch) {
    const u8 c = (u8)ch;
    return c == '_' || (c >= '0' && c <= '9') || ((c | 0x20u) >= 'a' && (c | 0x20u) <= 'z');
}

u32 indent_visual_cols(const char* s, u32 len, u32 tw) {
    u32 col = 0;
    for (u32 i = 0; i < len; ++i) {
        if (s[i] == '\t') col += tw - (col % tw);
        else ++col;
    }
    return col;
}

void detect_indent_unit(const TextBuf* b, u32 ref_line, char* unit, u32 cap, u32* out_len) {
    const u32 tw = b->tab_width ? b->tab_width : 4u;
    const u32 nlines = text_buf_line_count(b);
    bool use_tabs = false;
    bool decided = false;

    auto check_line = [&](u32 ln) -> bool {
        const u32 ls = text_buf_line_start(b, ln);
        const u32 fn = text_buf_first_nonblank(b, ln);
        if (fn == ls) return false;
        use_tabs = (b->text.data[ls] == '\t');
        decided = true;
        return true;
    };

    if (!check_line(ref_line)) {
        const u32 max_d = 64u;
        for (u32 d = 1u; d <= max_d && !decided; ++d) {
            if (ref_line >= d && check_line(ref_line - d)) break;
            if (ref_line + d < nlines && check_line(ref_line + d)) break;
        }
    }

    if (use_tabs) {
        if (cap >= 1u) unit[0] = '\t';
        *out_len = cap >= 1u ? 1u : 0u;
    } else {
        const u32 n = tw < cap ? tw : cap;
        if (n > 0) memset(unit, ' ', n);
        *out_len = n;
    }
}

bool append_line_indent(const TextBuf* b, u32 line, Vec<char>* out) {
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);
    if (fn <= ls) return true;
    return vec_append(out, b->text.data + ls, fn - ls);
}

bool append_indent_unit(const TextBuf* b, u32 ref_line, Vec<char>* out) {
    char unit[64];
    u32 ulen = 0;
    detect_indent_unit(b, ref_line, unit, sizeof(unit), &ulen);
    if (ulen == 0) return true;
    return vec_append(out, unit, ulen);
}

bool indents_equal(const TextBuf* b, u32 line, const Vec<char>* target) {
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);
    const u32 len = fn - ls;
    if (len != target->count) return false;
    return len == 0 || memcmp(b->text.data + ls, target->data, len) == 0;
}

// Scans from a bounded line boundary up to `end_off` on `target_line` tracking comments, strings, and brackets.
// When `query_closer` != 0 (e.g. '}', ')', ']'), also locates its matching opener before `end_off`.
void scan_code_context(const TextBuf* b, u32 target_line, u32 end_off, char query_closer, LineScan* out) {
    *out = {};
    out->stmt_line = target_line;
    out->ctrl_start_line = target_line;
    const u8 lang = b->hl_lang;
    const bool slash = has_slash_comments(lang);
    const bool hash = has_hash_comments(lang);
    const bool triple = (lang == HL_PYTHON);
    const bool backtick = (lang == HL_JS || lang == HL_TS || lang == HL_GO);
    const bool preproc_lang = (lang == HL_C || lang == HL_CSHARP);
    const bool rust_life = (lang == HL_RUST);
    const bool track_brackets = (indent_kind_for(lang) != IND_PLAIN);

    const char* s = b->text.data ? b->text.data : "";
    const u32 nlines = text_buf_line_count(b);
    if (target_line >= nlines) return;
    if (end_off > b->text.count) end_off = b->text.count;

    u32 start_line = target_line > MAX_INDENT_SCAN_LINES ? (target_line - MAX_INDENT_SCAN_LINES) : 0u;
    u32 scan_start = text_buf_line_start(b, start_line);
    if (end_off > scan_start && end_off - scan_start > MAX_BRACKET_SCAN) {
        start_line = text_buf_line_of(b, end_off - MAX_BRACKET_SCAN);
        if (start_line < target_line) ++start_line;
        scan_start = text_buf_line_start(b, start_line);
    }

    Vec<OpenTok> stack = {};
    bool in_block_comment = false;
    u32 block_comment_line = 0;
    bool in_backtick = false;
    char in_triple = 0;

    for (u32 ln = start_line; ln <= target_line; ++ln) {
        const u32 ls = text_buf_line_start(b, ln);
        const u32 le = text_buf_line_end(b, ln);
        const u32 limit = (ln == target_line && end_off < le) ? end_off : le;

        const bool line_started_bc = in_block_comment;
        const u32 line_bc_origin = block_comment_line;
        u32 cur_stmt_line = ln;
        u32 cur_ctrl_line = ln;
        char last_sig = 0;
        char prev_sig = 0;
        bool has_trailing_bs = false;
        bool has_code = false;
        bool in_line_comment = false;
        bool line_is_preproc = false;
        char unmatched_closer = 0;
        u32 opener_at_end_check = UINT32_MAX;

        u32 i = ls;
        while (i < limit && is_horiz_ws(s[i])) ++i;
        if (preproc_lang && !in_block_comment && !in_backtick && !in_triple && i < limit && s[i] == '#') {
            line_is_preproc = true;
        }

        while (i < limit) {
            if (in_block_comment) {
                if (s[i] == '*' && i + 1u < limit && s[i + 1u] == '/') {
                    in_block_comment = false;
                    i += 2u;
                } else {
                    ++i;
                }
                continue;
            }
            if (in_triple) {
                if (i + 2u < limit && s[i] == in_triple && s[i + 1u] == in_triple && s[i + 2u] == in_triple) {
                    in_triple = 0;
                    i += 3u;
                } else if (s[i] == '\\' && i + 1u < limit) {
                    i += 2u;
                } else {
                    ++i;
                }
                continue;
            }
            if (in_backtick) {
                if (s[i] == '\\' && i + 1u < limit) {
                    i += 2u;
                } else if (s[i] == '`') {
                    in_backtick = false;
                    i += 1u;
                    prev_sig = last_sig;
                    last_sig = '`';
                    has_code = true;
                } else {
                    ++i;
                }
                continue;
            }

            const char c = s[i];
            if (is_horiz_ws(c)) {
                ++i;
                continue;
            }
            if (slash && c == '/' && i + 1u < limit) {
                if (s[i + 1u] == '/') {
                    in_line_comment = true;
                    break;
                }
                if (s[i + 1u] == '*') {
                    in_block_comment = true;
                    block_comment_line = ln;
                    i += 2u;
                    continue;
                }
            }
            if (hash && c == '#') {
                in_line_comment = true;
                break;
            }

            // Trailing backslash continuation at end of line (outside comments/strings)
            if (c == '\\') {
                u32 k = i + 1u;
                while (k < limit && is_horiz_ws(s[k])) ++k;
                if (k == limit) {
                    has_trailing_bs = true;
                    break;
                }
            }

            // Triple-quoted Python strings
            if (triple && (c == '"' || c == '\'') && i + 2u < limit && s[i + 1u] == c && s[i + 2u] == c) {
                in_triple = c;
                i += 3u;
                prev_sig = last_sig;
                last_sig = c;
                has_code = true;
                continue;
            }

            // Single-line double-quoted string
            if (c == '"') {
                ++i;
                while (i < limit) {
                    if (s[i] == '\\' && i + 1u < limit) i += 2u;
                    else if (s[i] == '"') { ++i; break; }
                    else ++i;
                }
                prev_sig = last_sig;
                last_sig = '"';
                has_code = true;
                continue;
            }

            // Single-quoted char / string literal (skipping Rust lifetimes)
            if (c == '\'') {
                if (rust_life) {
                    const bool is_char = (i + 2u < limit && s[i + 1u] != '\\' && s[i + 2u] == '\'') ||
                                         (i + 3u < limit && s[i + 1u] == '\\' && s[i + 3u] == '\'');
                    if (!is_char) {
                        ++i;
                        prev_sig = last_sig;
                        last_sig = '\'';
                        has_code = true;
                        continue;
                    }
                }
                ++i;
                while (i < limit) {
                    if (s[i] == '\\' && i + 1u < limit) i += 2u;
                    else if (s[i] == '\'') { ++i; break; }
                    else ++i;
                }
                prev_sig = last_sig;
                last_sig = '\'';
                has_code = true;
                continue;
            }

            // Backtick string
            if (backtick && c == '`') {
                in_backtick = true;
                ++i;
                prev_sig = last_sig;
                last_sig = '`';
                has_code = true;
                continue;
            }

            // Numbers (consumes C++14 digit separators like 1'000'000)
            if (c >= '0' && c <= '9') {
                while (i < limit && (is_ident_byte(s[i]) || s[i] == '.' || s[i] == '\'')) ++i;
                prev_sig = last_sig;
                last_sig = '0';
                has_code = true;
                continue;
            }

            // Brackets
            if (track_brackets) {
                char partner = 0;
                bool is_open = false;
                if (bracket_info(c, &partner, &is_open)) {
                    if (is_open) {
                        OpenTok tok = { i, ln, cur_stmt_line, c };
                        vec_push(&stack, tok);
                        if (ln == target_line) opener_at_end_check = i;
                    } else {
                        for (u32 sp = stack.count; sp > 0; --sp) {
                            if (stack.data[sp - 1u].ch == partner) {
                                const OpenTok matched = stack.data[sp - 1u];
                                stack.count = sp - 1u;
                                if (matched.line < ln) {
                                    unmatched_closer = c;
                                    if (matched.stmt_line < cur_stmt_line) cur_stmt_line = matched.stmt_line;
                                    if (c != '}' && matched.stmt_line < cur_ctrl_line) cur_ctrl_line = matched.stmt_line;
                                    if (c == '}') cur_ctrl_line = ln;
                                }
                                break;
                            }
                        }
                    }
                }
            }

            prev_sig = last_sig;
            last_sig = c;
            has_code = true;
            ++i;
        }

        if (ln == target_line) {
            out->stmt_line = cur_stmt_line;
            out->ctrl_start_line = cur_ctrl_line;
            out->started_in_block_comment = line_started_bc;
            out->ended_in_block_comment = in_block_comment;
            out->in_ml_string = in_backtick || (in_triple != 0);
            out->in_line_comment = in_line_comment;
            out->closed_block_comment = line_started_bc && !in_block_comment;
            out->block_comment_line = line_started_bc ? line_bc_origin : block_comment_line;
            out->is_preproc = line_is_preproc;
            out->has_trailing_bs = has_trailing_bs;
            out->has_code = has_code;
            out->last_sig = last_sig;
            out->prev_sig = prev_sig;
            out->last_unmatched_closer = unmatched_closer;
            out->last_opener_at_end = (last_sig == '{' || last_sig == '(' || last_sig == '[') &&
                                      opener_at_end_check != UINT32_MAX;

            u32 unclosed = 0;
            for (u32 k = stack.count; k > 0; --k) {
                if (stack.data[k - 1u].line == target_line) ++unclosed;
                else break;
            }
            out->line_unclosed = unclosed;

            if (query_closer != 0) {
                char want_open = 0;
                bool is_open = false;
                if (bracket_info(query_closer, &want_open, &is_open) && !is_open) {
                    for (u32 sp = stack.count; sp > 0; --sp) {
                        if (stack.data[sp - 1u].ch == want_open) {
                            out->has_matched_opener = true;
                            out->matched_opener_off = stack.data[sp - 1u].off;
                            out->matched_opener_stmt_line = stack.data[sp - 1u].stmt_line;
                            break;
                        }
                    }
                }
            }
        }
    }

    vec_free(&stack);
}

// Advances *pos past horizontal whitespace, newlines (when across lines), and C-style comments within [pos, end_off).
bool skip_code_ws_comments(const char* s, u32* pos, u32 end_off, u8 lang) {
    const bool slash = has_slash_comments(lang);
    const bool hash = has_hash_comments(lang);
    u32 i = *pos;
    while (i < end_off) {
        const char c = s[i];
        if (c == ' ' || c == '\t' || c == '\n') {
            ++i;
            continue;
        }
        if (slash && c == '/' && i + 1u < end_off) {
            if (s[i + 1u] == '/') {
                while (i < end_off && s[i] != '\n') ++i;
                continue;
            }
            if (s[i + 1u] == '*') {
                i += 2u;
                while (i + 1u < end_off && !(s[i] == '*' && s[i + 1u] == '/')) ++i;
                i = (i + 1u < end_off) ? (i + 2u) : end_off;
                continue;
            }
        }
        if (hash && c == '#') {
            while (i < end_off && s[i] != '\n') ++i;
            continue;
        }
        break;
    }
    *pos = i;
    return i < end_off;
}

bool match_kw(const char* s, u32 pos, u32 end_off, const char* kw, u32 kw_len) {
    if (pos + kw_len > end_off) return false;
    if (memcmp(s + pos, kw, kw_len) != 0) return false;
    if (pos + kw_len < end_off && is_ident_byte(s[pos + kw_len])) return false;
    return true;
}

// Scans a balanced `(...)` starting at '(' at `*pos` within `end_off`, respecting strings and comments.
bool skip_balanced_parens(const char* s, u32* pos, u32 end_off, u8 lang) {
    if (*pos >= end_off || s[*pos] != '(') return false;
    const bool slash = has_slash_comments(lang);
    u32 i = *pos + 1u;
    u32 depth = 1u;
    while (i < end_off) {
        const char c = s[i];
        if (slash && c == '/' && i + 1u < end_off) {
            if (s[i + 1u] == '/') {
                while (i < end_off && s[i] != '\n') ++i;
                continue;
            }
            if (s[i + 1u] == '*') {
                i += 2u;
                while (i + 1u < end_off && !(s[i] == '*' && s[i + 1u] == '/')) ++i;
                i = (i + 1u < end_off) ? (i + 2u) : end_off;
                continue;
            }
        }
        if (c == '"' || c == '\'') {
            const char q = c;
            ++i;
            while (i < end_off && s[i] != '\n') {
                if (s[i] == '\\' && i + 1u < end_off) i += 2u;
                else if (s[i] == q) { ++i; break; }
                else ++i;
            }
            continue;
        }
        if (c == '(') ++depth;
        else if (c == ')') {
            if (--depth == 0u) {
                *pos = i + 1u;
                return true;
            }
        }
        ++i;
    }
    return false;
}

// True when [ctrl_start_line .. end_off) is an unbraced single-statement control header (`if (...)`, `else`, `else if (...)`, `for (...)`, `while (...)`, `do`).
bool is_unbraced_ctrl_header(const TextBuf* b, u32 ctrl_start_line, u32 end_off) {
    if (!b->text.data || ctrl_start_line > text_buf_line_of(b, end_off)) return false;
    const char* s = b->text.data;
    const u8 lang = b->hl_lang;
    u32 pos = text_buf_line_start(b, ctrl_start_line);
    if (!skip_code_ws_comments(s, &pos, end_off, lang)) return false;

    // Allow `} else` / `} else if (...)` (but NOT `} while (...)`).
    if (s[pos] == '}') {
        ++pos;
        if (!skip_code_ws_comments(s, &pos, end_off, lang)) return false;
        if (!match_kw(s, pos, end_off, "else", 4u)) return false;
    }

    if (match_kw(s, pos, end_off, "else", 4u)) {
        pos += 4u;
        if (!skip_code_ws_comments(s, &pos, end_off, lang)) return true;
        if (!match_kw(s, pos, end_off, "if", 2u)) return false;
        pos += 2u;
        if (!skip_code_ws_comments(s, &pos, end_off, lang)) return false;
        if (!skip_balanced_parens(s, &pos, end_off, lang)) return false;
        return !skip_code_ws_comments(s, &pos, end_off, lang);
    }

    if (match_kw(s, pos, end_off, "do", 2u)) {
        pos += 2u;
        return !skip_code_ws_comments(s, &pos, end_off, lang);
    }

    if (match_kw(s, pos, end_off, "if", 2u)) pos += 2u;
    else if (match_kw(s, pos, end_off, "for", 3u)) pos += 3u;
    else if (match_kw(s, pos, end_off, "while", 5u)) pos += 5u;
    else return false;

    if (!skip_code_ws_comments(s, &pos, end_off, lang)) return false;
    if (!skip_balanced_parens(s, &pos, end_off, lang)) return false;
    return !skip_code_ws_comments(s, &pos, end_off, lang);
}

enum LabelKind : u8 {
    LABEL_NONE = 0,
    LABEL_SWITCH = 1,   // case ...: / default:
    LABEL_ACCESS = 2,   // public: / private: / protected:
};

LabelKind classify_label_prefix(const char* s, u32 start, u32 end_off, u8 lang, bool expect_trailing_colon) {
    u32 pos = start;
    if (!skip_code_ws_comments(s, &pos, end_off, lang)) return LABEL_NONE;

    LabelKind kind = LABEL_NONE;
    if (match_kw(s, pos, end_off, "case", 4u)) {
        pos += 4u;
        if (pos >= end_off || (!is_horiz_ws(s[pos]) && s[pos] != '(')) return LABEL_NONE;
        kind = LABEL_SWITCH;
    } else if (match_kw(s, pos, end_off, "default", 7u)) {
        pos += 7u;
        kind = LABEL_SWITCH;
    } else if (lang == HL_C &&
               (match_kw(s, pos, end_off, "public", 6u) ||
                match_kw(s, pos, end_off, "private", 7u) ||
                match_kw(s, pos, end_off, "protected", 9u))) {
        while (pos < end_off && is_ident_byte(s[pos])) ++pos;
        kind = LABEL_ACCESS;
    } else {
        return LABEL_NONE;
    }

    // Check remaining tokens up to `end_off`: disallow ';', '{', '}', '?', and bare ':' (except '::' or final ':').
    const u32 body_end = expect_trailing_colon ? end_off : end_off;
    u32 paren_depth = 0;
    bool saw_final_colon = false;
    while (pos < body_end) {
        if (!skip_code_ws_comments(s, &pos, body_end, lang)) break;
        const char c = s[pos];
        if (c == '"' || c == '\'') {
            const char q = c;
            ++pos;
            while (pos < body_end && s[pos] != '\n') {
                if (s[pos] == '\\' && pos + 1u < body_end) pos += 2u;
                else if (s[pos] == q) { ++pos; break; }
                else ++pos;
            }
            continue;
        }
        if (c == '(') { ++paren_depth; ++pos; continue; }
        if (c == ')') { if (paren_depth > 0) --paren_depth; ++pos; continue; }
        if (c == ';' || c == '{' || c == '}' || (c == '?' && paren_depth == 0)) return LABEL_NONE;
        if (c == ':') {
            if (pos + 1u < body_end && s[pos + 1u] == ':') {
                pos += 2u;
                continue;
            }
            if (!expect_trailing_colon) return LABEL_NONE;
            ++pos;
            if (skip_code_ws_comments(s, &pos, body_end, lang)) return LABEL_NONE;
            saw_final_colon = true;
            break;
        }
        ++pos;
    }
    if (expect_trailing_colon && !saw_final_colon) return LABEL_NONE;
    return kind;
}

// Finds the previous non-blank, non-comment, non-preprocessor line before `from_line`.
bool find_prev_code_line(const TextBuf* b, u32 from_line, u32* out_line) {
    u32 checked = 0;
    u32 ln = from_line;
    while (ln > 0 && checked < 64u) {
        --ln;
        ++checked;
        const u32 le = text_buf_line_end(b, ln);
        const u32 fn = text_buf_first_nonblank(b, ln);
        if (fn == le) continue; // blank line
        LineScan sc;
        scan_code_context(b, ln, le, 0, &sc);
        if (sc.is_preproc) continue;
        if (!sc.has_code) continue; // pure comment line
        *out_line = ln;
        return true;
    }
    return false;
}

// Computes the indentation string (and optional block-comment "* " prefix) for a new line inserted after `end_off`
// on `target_line`.
bool compute_smart_indent_after(const TextBuf* b, u32 target_line, u32 end_off, Vec<char>* out_ins) {
    const IndentKind kind = indent_kind_for(b->hl_lang);
    const u32 ls = text_buf_line_start(b, target_line);
    const u32 fn = text_buf_first_nonblank(b, target_line);
    const u32 tw = b->tab_width ? b->tab_width : 4u;

    if (kind == IND_PLAIN || end_off <= fn) {
        const u32 indent_end = fn < end_off ? fn : end_off;
        if (indent_end > ls) return vec_append(out_ins, b->text.data + ls, indent_end - ls);
        return true;
    }

    LineScan scan;
    scan_code_context(b, target_line, end_off, 0, &scan);

    // Block comment continuation ("/* ..." or " * ...")
    if (scan.ended_in_block_comment) {
        if (fn < end_off) {
            const char* p = b->text.data + fn;
            const u32 rem = end_off - fn;
            if (rem >= 2u && p[0] == '/' && p[1] == '*') {
                if (!append_line_indent(b, target_line, out_ins)) return false;
                return vec_append(out_ins, " * ", 3u);
            }
            if (p[0] == '*') {
                if (!append_line_indent(b, target_line, out_ins)) return false;
                return vec_append(out_ins, "* ", 2u);
            }
        }
        return append_line_indent(b, target_line, out_ins);
    }

    // Closing a multi-line block comment (" */") -> align back to opening "/*" line's indent.
    if (scan.closed_block_comment && !scan.has_code && fn < end_off && b->text.data[fn] == '*') {
        return append_line_indent(b, scan.block_comment_line, out_ins);
    }

    // Python / YAML
    if (kind == IND_COLON) {
        if (!append_line_indent(b, scan.stmt_line, out_ins)) return false;
        if (scan.line_unclosed > 0 || scan.last_sig == ':') {
            return append_indent_unit(b, scan.stmt_line, out_ins);
        }
        return true;
    }

    // Brace / C-family languages (IND_BRACE)
    // 1. Line ends with or has unclosed opener(s) '{', '(', '['
    if (scan.line_unclosed > 0 || scan.last_opener_at_end) {
        if (!append_line_indent(b, scan.stmt_line, out_ins)) return false;
        return append_indent_unit(b, scan.stmt_line, out_ins);
    }

    // 2. case / default / C++ access specifier ending with ':'
    if (scan.last_sig == ':' && scan.prev_sig != ':' && !scan.is_preproc) {
        const u32 stmt_ls = text_buf_line_start(b, scan.stmt_line);
        if (classify_label_prefix(b->text.data, stmt_ls, end_off, b->hl_lang, true) != LABEL_NONE) {
            if (!append_line_indent(b, scan.stmt_line, out_ins)) return false;
            return append_indent_unit(b, scan.stmt_line, out_ins);
        }
    }

    // 3. Unbraced C-family control header (`if (...)`, `else`, `else if (...)`, `for (...)`, `while (...)`, `do`)
    if (supports_unbraced_ctrl(b->hl_lang) && !scan.is_preproc &&
        is_unbraced_ctrl_header(b, scan.ctrl_start_line, end_off)) {
        if (!append_line_indent(b, scan.stmt_line, out_ins)) return false;
        return append_indent_unit(b, scan.stmt_line, out_ins);
    }

    // 4. Trailing backslash macro continuation (`#define FOO \`)
    if (scan.has_trailing_bs) {
        if (!append_line_indent(b, scan.stmt_line, out_ins)) return false;
        bool prev_had_bs = false;
        if (scan.stmt_line > 0) {
            LineScan pscan;
            scan_code_context(b, scan.stmt_line - 1u, text_buf_line_end(b, scan.stmt_line - 1u), 0, &pscan);
            prev_had_bs = pscan.has_trailing_bs;
        }
        if (!prev_had_bs) return append_indent_unit(b, scan.stmt_line, out_ins);
        return true;
    }

    // 5. Finishing a backslash continuation chain
    if (scan.stmt_line > 0) {
        u32 p = scan.stmt_line - 1u;
        LineScan pscan;
        scan_code_context(b, p, text_buf_line_end(b, p), 0, &pscan);
        if (pscan.has_trailing_bs) {
            while (p > 0) {
                LineScan prev2;
                scan_code_context(b, p - 1u, text_buf_line_end(b, p - 1u), 0, &prev2);
                if (!prev2.has_trailing_bs) break;
                --p;
            }
            return append_line_indent(b, p, out_ins);
        }
    }

    // 6. Finishing a single-statement body of one or more enclosing unbraced control headers
    if (supports_unbraced_ctrl(b->hl_lang) && !scan.is_preproc &&
        (scan.last_sig == ';' || scan.last_sig == '}')) {
        u32 cur_ref = scan.stmt_line;
        u32 cur_cols = indent_visual_cols(b->text.data + text_buf_line_start(b, cur_ref),
                                          text_buf_first_nonblank(b, cur_ref) - text_buf_line_start(b, cur_ref), tw);
        u32 dedent_to = UINT32_MAX;
        for (u32 step = 0; step < 32u; ++step) {
            u32 prev_ln = 0;
            if (!find_prev_code_line(b, cur_ref, &prev_ln)) break;
            const u32 prev_le = text_buf_line_end(b, prev_ln);
            LineScan pscan;
            scan_code_context(b, prev_ln, prev_le, 0, &pscan);
            if (pscan.is_preproc) break;
            const u32 p_ls = text_buf_line_start(b, pscan.stmt_line);
            const u32 p_fn = text_buf_first_nonblank(b, pscan.stmt_line);
            const u32 p_cols = indent_visual_cols(b->text.data + p_ls, p_fn - p_ls, tw);
            if (p_cols < cur_cols && is_unbraced_ctrl_header(b, pscan.ctrl_start_line, prev_le)) {
                dedent_to = pscan.stmt_line;
                cur_ref = pscan.stmt_line;
                cur_cols = p_cols;
            } else {
                break;
            }
        }
        if (dedent_to != UINT32_MAX) {
            return append_line_indent(b, dedent_to, out_ins);
        }
    }

    return append_line_indent(b, scan.stmt_line, out_ins);
}

// Handles electric auto-dedent / label alignment when typing a single character (`}`, `)`, `]`, `{`, `:`).
// Sets `*handled = true` and returns the text_buf_replace result when an electric edit replaced normal insertion.
bool try_electric_indent(TextBuf* b, char ch, bool* handled) {
    *handled = false;
    const IndentKind kind = indent_kind_for(b->hl_lang);
    if (kind == IND_PLAIN) return false;

    const u32 line = text_buf_line_of(b, b->cursor);
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);

    // 1. Closing bracket '}', ')', ']' on a whitespace-only prefix -> align with matching opener's statement indent.
    if (ch == '}' || ch == ')' || ch == ']') {
        if (b->cursor > fn) return false;
        LineScan scan;
        scan_code_context(b, line, b->cursor, ch, &scan);
        if (scan.ended_in_block_comment || scan.in_ml_string || !scan.has_matched_opener) return false;

        Vec<char> ins = {};
        bool ok = append_line_indent(b, scan.matched_opener_stmt_line, &ins);
        if (ok && !indents_equal(b, line, &ins)) {
            ok = vec_push(&ins, ch);
            if (ok) {
                *handled = true;
                ok = text_buf_replace(b, ls, b->cursor, ins.data, ins.count, TEXT_COAL_NONE);
            }
            vec_free(&ins);
            return ok;
        }
        vec_free(&ins);
        return false;
    }

    // 2. Allman-style '{' on a whitespace-only prefix right after an unbraced control header -> align to header.
    if (ch == '{' && supports_unbraced_ctrl(b->hl_lang)) {
        if (b->cursor > fn || b->cursor == ls) return false;
        LineScan cur_scan;
        scan_code_context(b, line, b->cursor, 0, &cur_scan);
        if (cur_scan.ended_in_block_comment || cur_scan.in_ml_string) return false;

        u32 prev_ln = 0;
        if (!find_prev_code_line(b, line, &prev_ln)) return false;
        const u32 prev_le = text_buf_line_end(b, prev_ln);
        LineScan pscan;
        scan_code_context(b, prev_ln, prev_le, 0, &pscan);
        if (pscan.is_preproc || !is_unbraced_ctrl_header(b, pscan.ctrl_start_line, prev_le)) return false;

        const u32 tw = b->tab_width ? b->tab_width : 4u;
        const u32 p_ls = text_buf_line_start(b, pscan.stmt_line);
        const u32 p_fn = text_buf_first_nonblank(b, pscan.stmt_line);
        const u32 p_cols = indent_visual_cols(b->text.data + p_ls, p_fn - p_ls, tw);
        const u32 cur_cols = indent_visual_cols(b->text.data + ls, b->cursor - ls, tw);
        if (p_cols >= cur_cols) return false;

        Vec<char> ins = {};
        bool ok = append_line_indent(b, pscan.stmt_line, &ins) && vec_push(&ins, '{');
        if (ok) {
            *handled = true;
            ok = text_buf_replace(b, ls, b->cursor, ins.data, ins.count, TEXT_COAL_NONE);
        }
        vec_free(&ins);
        return ok;
    }

    // 3. ':' completing `case ...:` / `default:` / `public:` / `private:` / `protected:` -> align to earlier sibling.
    if (ch == ':' && kind == IND_BRACE) {
        if (b->cursor <= fn) return false;
        LineScan scan;
        scan_code_context(b, line, b->cursor, '}', &scan);
        if (scan.ended_in_block_comment || scan.in_ml_string || scan.in_line_comment || !scan.has_matched_opener) {
            return false;
        }
        const LabelKind lk = classify_label_prefix(b->text.data, fn, b->cursor, b->hl_lang, false);
        if (lk == LABEL_NONE) return false;

        const u32 opener_ln = text_buf_line_of(b, scan.matched_opener_off);
        const char* s = b->text.data;
        u32 depth = 0;
        u32 sib_line = UINT32_MAX;
        bool in_bc = false;
        const bool slash = has_slash_comments(b->hl_lang);

        for (u32 ln = opener_ln; ln < line && sib_line == UINT32_MAX; ++ln) {
            const u32 lstart = (ln == opener_ln) ? (scan.matched_opener_off + 1u) : text_buf_line_start(b, ln);
            const u32 lend = text_buf_line_end(b, ln);
            if (!in_bc && ln > opener_ln && depth == 0u) {
                const u32 lfn = text_buf_first_nonblank(b, ln);
                if (lfn < lend && classify_label_prefix(s, lfn, lend, b->hl_lang, true) == lk) {
                    sib_line = ln;
                    break;
                }
            }
            for (u32 i = lstart; i < lend;) {
                if (in_bc) {
                    if (s[i] == '*' && i + 1u < lend && s[i + 1u] == '/') { in_bc = false; i += 2u; }
                    else ++i;
                    continue;
                }
                if (slash && s[i] == '/' && i + 1u < lend) {
                    if (s[i + 1u] == '/') break;
                    if (s[i + 1u] == '*') { in_bc = true; i += 2u; continue; }
                }
                if (s[i] == '"' || s[i] == '\'') {
                    const char q = s[i++];
                    while (i < lend) {
                        if (s[i] == '\\' && i + 1u < lend) i += 2u;
                        else if (s[i] == q) { ++i; break; }
                        else ++i;
                    }
                    continue;
                }
                if (s[i] == '{') ++depth;
                else if (s[i] == '}' && depth > 0) --depth;
                ++i;
            }
        }

        if (sib_line == UINT32_MAX) return false;
        Vec<char> ins = {};
        bool ok = append_line_indent(b, sib_line, &ins);
        if (ok && !indents_equal(b, line, &ins)) {
            ok = vec_append(&ins, s + fn, b->cursor - fn) && vec_push(&ins, ':');
            if (ok) {
                *handled = true;
                ok = text_buf_replace(b, ls, b->cursor, ins.data, ins.count, TEXT_COAL_NONE);
            }
            vec_free(&ins);
            return ok;
        }
        vec_free(&ins);
        return false;
    }

    return false;
}

} // namespace

// --- Lifecycle ---

void text_buf_init(TextBuf* b, u32 tab_width, u8 hl_lang) {
    *b = {};
    b->tab_width = tab_width ? tab_width : 4u;
    b->hl_lang = hl_lang;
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
    if (!had_sel && len == 1u && coalesce == TEXT_COAL_INSERT) {
        bool handled = false;
        const bool ok = try_electric_indent(b, s[0], &handled);
        if (handled) return ok;
    }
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
    const u32 le = text_buf_line_end(b, line);

    // Split `{|}`, `(|)`, `[|]` into three lines with indented middle line and aligned closing line.
    if (indent_kind_for(b->hl_lang) != IND_PLAIN && text_buf_line_of(b, z) == line) {
        u32 left = a;
        while (left > ls && is_horiz_ws(b->text.data[left - 1u])) --left;
        u32 right = z;
        while (right < le && is_horiz_ws(b->text.data[right])) ++right;
        char partner = 0;
        bool is_open = false;
        if (left > ls && right < le &&
            bracket_info(b->text.data[left - 1u], &partner, &is_open) &&
            is_open && b->text.data[right] == partner) {
            LineScan scan;
            scan_code_context(b, line, left, 0, &scan);
            if (!scan.ended_in_block_comment && !scan.in_ml_string && !scan.in_line_comment &&
                scan.last_opener_at_end) {
                Vec<char> base = {};
                Vec<char> ins = {};
                bool ok = append_line_indent(b, scan.stmt_line, &base);
                char unit[64];
                u32 ulen = 0;
                detect_indent_unit(b, scan.stmt_line, unit, sizeof(unit), &ulen);
                if (ok && vec_push(&ins, '\n') &&
                    (base.count == 0 || vec_append(&ins, base.data, base.count)) &&
                    (ulen == 0 || vec_append(&ins, unit, ulen))) {
                    const u32 mid_cur = left + ins.count;
                    if (vec_push(&ins, '\n') &&
                        (base.count == 0 || vec_append(&ins, base.data, base.count))) {
                        text_buf_begin_group(b);
                        ok = text_buf_replace(b, left, right, ins.data, ins.count, TEXT_COAL_NONE);
                        if (ok) {
                            b->cursor = mid_cur;
                            b->anchor = mid_cur;
                            b->desired_col = UINT32_MAX;
                        }
                        text_buf_end_group(b);
                        vec_free(&base);
                        vec_free(&ins);
                        return ok;
                    }
                }
                vec_free(&base);
                vec_free(&ins);
            }
        }
    }

    Vec<char> ins = {};
    if (!vec_push(&ins, '\n') || !compute_smart_indent_after(b, line, a, &ins)) {
        vec_free(&ins);
        return false;
    }
    const bool ok = text_buf_replace(b, a, z, ins.data, ins.count, TEXT_COAL_NONE);
    vec_free(&ins);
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
    const u32 le = text_buf_line_end(b, line);

    Vec<char> ins = {};
    if (!vec_push(&ins, '\n') || !compute_smart_indent_after(b, line, le, &ins)) {
        vec_free(&ins);
        return false;
    }
    const bool ok = text_buf_replace(b, le, le, ins.data, ins.count, TEXT_COAL_NONE);
    vec_free(&ins);
    return ok;
}

bool text_buf_insert_line_above(TextBuf* b) {
    const u32 line = text_buf_line_of(b, b->cursor);
    const u32 ls = text_buf_line_start(b, line);
    const u32 fn = text_buf_first_nonblank(b, line);

    Vec<char> ins = {};
    if (indent_kind_for(b->hl_lang) != IND_PLAIN && line > 0) {
        const u32 prev = line - 1u;
        const u32 prev_fn = text_buf_first_nonblank(b, prev);
        const u32 prev_le = text_buf_line_end(b, prev);
        if (prev_fn == prev_le) {
            const u32 prev_ls = text_buf_line_start(b, prev);
            const u32 tw = b->tab_width ? b->tab_width : 4u;
            const u32 cur_cols = indent_visual_cols(b->text.data + ls, fn - ls, tw);
            const u32 prev_cols = indent_visual_cols(b->text.data + prev_ls, prev_fn - prev_ls, tw);
            if (!append_line_indent(b, prev_cols > cur_cols ? prev : line, &ins)) {
                vec_free(&ins);
                return false;
            }
        } else {
            if (!compute_smart_indent_after(b, prev, prev_le, &ins)) { vec_free(&ins); return false; }
            const u32 tw = b->tab_width ? b->tab_width : 4u;
            const u32 cur_cols = indent_visual_cols(b->text.data + ls, fn - ls, tw);
            const u32 comp_cols = indent_visual_cols(ins.data ? ins.data : "", ins.count, tw);
            if (cur_cols > comp_cols) {
                ins.count = 0;
                if (!append_line_indent(b, line, &ins)) { vec_free(&ins); return false; }
            }
        }
    } else {
        if (!append_line_indent(b, line, &ins)) { vec_free(&ins); return false; }
    }

    const u32 indent_len = ins.count;
    if (!vec_push(&ins, '\n')) {
        vec_free(&ins);
        return false;
    }

    text_buf_begin_group(b);
    const bool ok = text_buf_replace(b, ls, ls, ins.data, ins.count, TEXT_COAL_NONE);
    if (ok) {
        b->cursor = ls + indent_len;
        b->anchor = b->cursor;
        b->desired_col = UINT32_MAX;
    }
    text_buf_end_group(b);
    vec_free(&ins);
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
