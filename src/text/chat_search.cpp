// Pure search over rendered chat content (text/chat_search.h).
#include "text/chat_search.h"
#include <string.h>

namespace {

u8 ascii_lower(u8 c) { return (c >= 'A' && c <= 'Z') ? (u8)(c + 32) : c; }

bool word_byte(u8 c) {
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

bool is_pure_ascii(const char* s, u32 len) {
    for (u32 i = 0; i < len; ++i)
        if ((u8)s[i] >= 0x80) return false;
    return true;
}

// Decodes one UTF-8 scalar at s[pos..len). Invalid bytes yield unique values >= 0x110000 and advance 1 byte.
u32 utf8_next(const char* s, u32 len, u32 pos, u32* adv) {
    const u8 b0 = (u8)s[pos];
    if (b0 < 0x80) {
        *adv = 1;
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && pos + 1 < len) {
        const u8 b1 = (u8)s[pos + 1];
        if ((b1 & 0xC0) == 0x80) {
            const u32 cp = ((u32)(b0 & 0x1F) << 6) | (u32)(b1 & 0x3F);
            if (cp >= 0x80) {
                *adv = 2;
                return cp;
            }
        }
    } else if ((b0 & 0xF0) == 0xE0 && pos + 2 < len) {
        const u8 b1 = (u8)s[pos + 1], b2 = (u8)s[pos + 2];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            const u32 cp = ((u32)(b0 & 0x0F) << 12) | ((u32)(b1 & 0x3F) << 6) | (u32)(b2 & 0x3F);
            if (cp >= 0x800 && (cp < 0xD800 || cp > 0xDFFF)) {
                *adv = 3;
                return cp;
            }
        }
    } else if ((b0 & 0xF8) == 0xF0 && pos + 3 < len) {
        const u8 b1 = (u8)s[pos + 1], b2 = (u8)s[pos + 2], b3 = (u8)s[pos + 3];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            const u32 cp = ((u32)(b0 & 0x07) << 18) | ((u32)(b1 & 0x3F) << 12) | ((u32)(b2 & 0x3F) << 6) | (u32)(b3 & 0x3F);
            if (cp >= 0x10000 && cp <= 0x10FFFF) {
                *adv = 4;
                return cp;
            }
        }
    }
    *adv = 1;
    return 0x110000u + b0;
}

u32 fold_cp(u32 cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if ((cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00DE)) return cp + 0x20;   // Latin-1
    if ((cp >= 0x0100 && cp <= 0x012E) || (cp >= 0x0132 && cp <= 0x0136) || (cp >= 0x014A && cp <= 0x0176)) return cp | 1u;
    if ((cp >= 0x0139 && cp <= 0x0147) || (cp >= 0x0179 && cp <= 0x017D)) return cp + ((cp & 1u) ? 1u : 0u);
    if (cp == 0x0178) return 0x00FF;                                                          // Ÿ -> ÿ
    if ((cp >= 0x0391 && cp <= 0x03A1) || (cp >= 0x03A3 && cp <= 0x03AB)) return cp + 0x20;   // Greek
    if (cp >= 0x0410 && cp <= 0x042F) return cp + 0x20;                                       // Cyrillic
    if (cp == 0x0401) return 0x0451;                                                          // Ё -> ё
    return cp;
}

bool whole_word_ok(const char* text, u32 len, u32 start, u32 end, const char* query, u32 qlen) {
    if (word_byte((u8)query[0]) && start > 0 && word_byte((u8)text[start - 1])) return false;
    if (word_byte((u8)query[qlen - 1]) && end < len && word_byte((u8)text[end])) return false;
    return true;
}

void push_match(Vec<ChatMatch>* out, u32 msg, u32 part, u8 sub, u32 block, u32 start, u32 end) {
    if (out->count >= CHAT_SEARCH_MAX_MATCHES) return;
    ChatMatch m = {};
    m.msg = msg;
    m.part = part;
    m.sub = sub;
    m.block = block;
    m.start = start;
    m.end = end;
    vec_push(out, m);
}

u64 msg_order_key(u32 msg) { return msg == CHAT_MATCH_LIVE ? 0xFFFFFFFFull : (u64)msg; }

}  // namespace

void chat_search_text(const char* text, u32 len, const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                      u32 msg, u32 part, u8 sub, u32 block, Vec<ChatMatch>* out) {
    if (!text || !query || !qlen || !len || !out || out->count >= CHAT_SEARCH_MAX_MATCHES) return;

    // Fast path for exact byte match or pure-ASCII case-insensitive match.
    if (case_sensitive) {
        if (qlen > len) return;
        const u32 last = len - qlen;
        const char q0 = query[0];
        u32 i = 0;
        while (i <= last && out->count < CHAT_SEARCH_MAX_MATCHES) {
            const char* hit = (const char*)memchr(text + i, q0, (size_t)(last - i + 1));
            if (!hit) break;
            i = (u32)(hit - text);
            if ((qlen == 1 || !memcmp(text + i + 1, query + 1, qlen - 1)) &&
                (!whole_word || whole_word_ok(text, len, i, i + qlen, query, qlen))) {
                push_match(out, msg, part, sub, block, i, i + qlen);
                i += qlen;
            } else {
                ++i;
            }
        }
        return;
    }

    if (is_pure_ascii(query, qlen)) {
        if (qlen > len) return;
        const u32 last = len - qlen;
        const u8 q0 = ascii_lower((u8)query[0]);
        u32 i = 0;
        while (i <= last && out->count < CHAT_SEARCH_MAX_MATCHES) {
            if (ascii_lower((u8)text[i]) != q0) {
                ++i;
                continue;
            }
            bool ok = true;
            for (u32 k = 1; k < qlen; ++k) {
                if (ascii_lower((u8)text[i + k]) != ascii_lower((u8)query[k])) {
                    ok = false;
                    break;
                }
            }
            if (ok && (!whole_word || whole_word_ok(text, len, i, i + qlen, query, qlen))) {
                push_match(out, msg, part, sub, block, i, i + qlen);
                i += qlen;
            } else {
                ++i;
            }
        }
        return;
    }

    // Unicode case-insensitive search (handles non-ASCII Latin, Greek, Cyrillic scalars cleanly).
    u32 q0_adv = 1;
    const u32 q0 = fold_cp(utf8_next(query, qlen, 0, &q0_adv));
    u32 i = 0;
    while (i < len && out->count < CHAT_SEARCH_MAX_MATCHES) {
        if (q0 >= 0x80 && (u8)text[i] < 0x80) {
            ++i;
            continue;
        }
        u32 t_adv = 1;
        const u32 tcp0 = fold_cp(utf8_next(text, len, i, &t_adv));
        if (tcp0 != q0) {
            i += t_adv;
            continue;
        }
        u32 tp = i + t_adv, qp = q0_adv;
        bool ok = true;
        while (qp < qlen) {
            if (tp >= len) {
                ok = false;
                break;
            }
            u32 ta = 1, qa = 1;
            const u32 tc = fold_cp(utf8_next(text, len, tp, &ta));
            const u32 qc = fold_cp(utf8_next(query, qlen, qp, &qa));
            if (tc != qc) {
                ok = false;
                break;
            }
            tp += ta;
            qp += qa;
        }
        if (ok && (!whole_word || whole_word_ok(text, len, i, tp, query, qlen))) {
            push_match(out, msg, part, sub, block, i, tp);
            i = tp > i ? tp : i + 1;
        } else {
            i += t_adv;
        }
    }
}

bool chat_search_md_block_text(const MdDoc* doc, u32 block_id, Vec<char>* scratch,
                               const char** out_text, u32* out_len) {
    *out_text = "";
    *out_len = 0;
    if (!doc || block_id >= doc->blocks.count || !scratch) return false;
    const MdBlock* b = &doc->blocks.data[block_id];
    switch (b->kind) {
        case MD_PARAGRAPH:
        case MD_HEADING:
        case MD_CELL: {
            scratch->count = 0;
            for (u32 i = 0; i < b->span_count; ++i) {
                const u32 si = b->span_first + i;
                if (si >= doc->spans.count) break;
                const MdSpan* s = &doc->spans.data[si];
                if (s->kind == MD_HARDBREAK) vec_push(scratch, '\n');
                else if (s->kind == MD_SOFTBREAK) vec_push(scratch, ' ');
                else if (s->len) vec_append(scratch, md_buf(doc, s->text), s->len);
            }
            if (!scratch->count) return false;
            *out_text = scratch->data;
            *out_len = scratch->count;
            return true;
        }
        case MD_CODE:
            if (!b->text_len) return false;
            *out_text = md_buf(doc, b->text);
            *out_len = b->text_len;
            return true;
        default:
            return false;
    }
}

namespace {

// Visits the searchable leaf blocks of `doc` (paragraphs, headings, table cells, code) in exact md_draw order.
template <class F> void walk_md_leaves(const MdDoc* doc, const F& visit) {
    if (!doc || !doc->blocks.count) return;
    const u32 root_child = doc->blocks.data[0].first_child;
    if (root_child == MD_NONE) return;

    constexpr u32 MAX_STACK = 2 * MD_MAX_DEPTH + 16;
    u32 stack[MAX_STACK];
    u32 sp = 0;
    stack[sp++] = root_child;

    while (sp > 0) {
        const u32 id = stack[--sp];
        if (id >= doc->blocks.count) continue;
        const MdBlock* b = &doc->blocks.data[id];
        if (b->next != MD_NONE && sp < MAX_STACK) stack[sp++] = b->next;

        switch (b->kind) {
            case MD_PARAGRAPH:
            case MD_HEADING:
            case MD_CELL:
            case MD_CODE:
                if (!visit(id)) return;
                break;
            case MD_QUOTE:
            case MD_LIST:
            case MD_ITEM:
            case MD_TABLE:
            case MD_ROW:
                if (b->first_child != MD_NONE && sp < MAX_STACK) stack[sp++] = b->first_child;
                break;
            default:
                break;
        }
    }
}

}  // namespace

void chat_search_md(const MdDoc* doc, const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                    u32 msg, u32 part, Vec<char>* scratch, Vec<ChatMatch>* out) {
    if (!doc || !query || !qlen || !scratch || !out) return;
    walk_md_leaves(doc, [&](u32 id) {
        if (out->count >= CHAT_SEARCH_MAX_MATCHES) return false;
        const char* btext = nullptr;
        u32 blen = 0;
        if (chat_search_md_block_text(doc, id, scratch, &btext, &blen))
            chat_search_text(btext, blen, query, qlen, case_sensitive, whole_word, msg, part, CHAT_SUB_MAIN, id, out);
        return true;
    });
}

void chat_search_md_leaves(const MdDoc* doc, Vec<u32>* out) {
    out->count = 0;
    walk_md_leaves(doc, [&](u32 id) { return vec_push(out, id); });
}

void chat_search_snippet(const char* text, u32 len, u32 match_start, u32 match_end,
                         char* out, u32 cap, u32* hl_start, u32* hl_end) {
    if (hl_start) *hl_start = 0;
    if (hl_end) *hl_end = 0;
    if (!cap) return;
    out[0] = 0;
    if (!text || !len || cap == 1) return;

    if (match_start > len) match_start = len;
    if (match_end < match_start) match_end = match_start;
    if (match_end > len) match_end = len;

    // Strip any leading Private Use Area icon glyph (U+E000..U+F8FF) + padding spaces from formatted labels.
    u32 base = 0;
    if (len >= 3) {
        u32 adv = 1;
        const u32 cp = utf8_next(text, len, 0, &adv);
        if (adv == 3 && cp >= 0xE000 && cp <= 0xF8FF) {
            u32 p = adv;
            while (p < len && text[p] == ' ') ++p;
            if (p <= match_start) base = p;
        }
    }

    // Bound to the surrounding line (unless the match itself spans a newline).
    u32 line0 = match_start;
    while (line0 > base && match_start - line0 < 80) {
        const char c = text[line0 - 1];
        if (c == '\n' || c == '\r') break;
        --line0;
    }
    while (line0 < match_start && (text[line0] == ' ' || text[line0] == '\t')) ++line0;

    u32 raw_line1 = match_end;
    while (raw_line1 < len && raw_line1 - match_end < 140) {
        const char c = text[raw_line1];
        if (c == '\n' || c == '\r') break;
        ++raw_line1;
    }
    const bool more_on_line = (raw_line1 < len && text[raw_line1] != '\n' && text[raw_line1] != '\r');
    u32 line1 = raw_line1;
    while (line1 > match_end && (text[line1 - 1] == ' ' || text[line1 - 1] == '\t')) --line1;

    u32 win0 = line0;
    bool lead_ell = false;
    if (match_start - line0 > 46) {
        win0 = match_start - 40;
        while (win0 < match_start && ((u8)text[win0] & 0xC0) == 0x80) ++win0;
        for (u32 k = win0; k < match_start && k < win0 + 14; ++k) {
            if (text[k] == ' ' || text[k] == '\t') {
                while (k < match_start && (text[k] == ' ' || text[k] == '\t')) ++k;
                win0 = k;
                break;
            }
        }
        lead_ell = (win0 > line0);
    }

    u32 n = 0;
    if (lead_ell && n + 5 <= cap) {
        memcpy(out + n, "\xE2\x80\xA6 ", 4);
        n += 4;
    }

    const u32 reserve_tail = cap > 8 ? 4u : 1u;     // room for trailing "…\0"
    u32 hs = n, he = n;
    bool hs_set = false, he_set = false;
    bool prev_space = (n > 0 && out[n - 1] == ' ');
    u32 i = win0;
    while (i < line1) {
        if (!hs_set && i >= match_start) { hs = n; hs_set = true; }
        if (!he_set && i >= match_end) { he = n; he_set = true; }

        u32 adv = 1;
        const u32 cp = utf8_next(text, line1, i, &adv);
        if ((u8)text[i] <= 0x20) {
            if (!prev_space) {
                if (n + 1 + reserve_tail > cap) break;
                out[n++] = ' ';
                prev_space = true;
            }
            i += adv;
            continue;
        }
        if (cp >= 0x110000u) {  // replace invalid UTF-8 byte cleanly
            if (n + 1 + reserve_tail > cap) break;
            out[n++] = '?';
            prev_space = false;
            i += adv;
            continue;
        }
        if (n + adv + reserve_tail > cap) break;
        memcpy(out + n, text + i, adv);
        n += adv;
        prev_space = false;
        i += adv;
    }
    if (!hs_set) hs = n;
    if (!he_set) he = n;
    while (n > he && n > 0 && out[n - 1] == ' ') --n;
    if ((i < line1 || more_on_line) && n + 4 <= cap) {
        memcpy(out + n, "\xE2\x80\xA6", 3);
        n += 3;
    }
    out[n] = 0;
    if (hl_start) *hl_start = hs;
    if (hl_end) *hl_end = he;
}

i32 chat_search_step(u32 count, i32 current, bool forward) {
    if (!count) return -1;
    if (current < 0 || (u32)current >= count) return forward ? 0 : (i32)(count - 1);
    return forward ? (i32)(((u32)current + 1) % count) : (i32)(((u32)current + count - 1) % count);
}

int chat_match_cmp(const ChatMatch& a, const ChatMatch& b) {
    const u64 ma = msg_order_key(a.msg), mb = msg_order_key(b.msg);
    if (ma != mb) return ma < mb ? -1 : 1;
    if (a.part != b.part) return a.part < b.part ? -1 : 1;
    if (a.sub != b.sub) return a.sub < b.sub ? -1 : 1;
    if (a.block != b.block) return a.block < b.block ? -1 : 1;
    if (a.start != b.start) return a.start < b.start ? -1 : 1;
    return 0;
}

void chat_match_msg_range(const ChatMatch* matches, u32 count, u32 msg, u32* first, u32* end) {
    const u64 want = msg_order_key(msg);
    u32 lo = 0, hi = count;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        if (msg_order_key(matches[mid].msg) < want) lo = mid + 1;
        else hi = mid;
    }
    *first = lo;
    hi = count;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        if (msg_order_key(matches[mid].msg) <= want) lo = mid + 1;
        else hi = mid;
    }
    *end = lo;
}

i32 chat_search_pick_from(const ChatMatch* matches, u32 count, const ChatMatch& anchor) {
    if (!count) return -1;
    u32 lo = 0, hi = count;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        if (chat_match_cmp(matches[mid], anchor) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < count ? (i32)lo : 0;
}
