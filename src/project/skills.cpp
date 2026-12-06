// SKILL.md frontmatter (tolerant YAML subset), skill list helpers and the prompt index (skills.h). Pure.
#include "zc/json.h"
#include "zc/str.h"
#include "project/skills.h"
#include <string.h>

namespace {
struct Line {
    const char* s;
    u32 len;            // without the line break
    u32 next;           // offset of the following line
};

inline bool is_blank(char c) { return c == ' ' || c == '\t'; }

Line line_at(const char* t, u32 len, u32 pos) {
    Line l = { t + pos, 0, len };
    const char* nl = (const char*)memchr(t + pos, '\n', len - pos);
    u32 e = nl ? (u32)(nl - t) : len;
    l.next = nl ? e + 1 : len;
    while (e > pos && (t[e - 1] == '\r' || is_blank(t[e - 1]))) --e;
    l.len = e - pos;
    return l;
}

u32 indent_of(const Line& l) {
    u32 i = 0;
    while (i < l.len && is_blank(l.s[i])) ++i;
    return i;
}

bool is_fence(const Line& l) {
    return (l.len == 3 && (!memcmp(l.s, "---", 3) || !memcmp(l.s, "...", 3)));
}

// Bounded string builder for one value.
struct Val {
    char* buf;
    u32 cap, len;
};

void val_put(Val* v, const char* s, u32 n) {
    if (v->len + 1 >= v->cap) return;
    if (n > v->cap - 1 - v->len) {
        n = v->cap - 1 - v->len;
        while (n && ((u8)s[n] & 0xC0) == 0x80) --n;     // don't split a UTF-8 sequence
    }
    memcpy(v->buf + v->len, s, n);
    v->len += n;
    v->buf[v->len] = 0;
}

void val_trim(Val* v) {
    u32 s = 0, e = v->len;
    while (s < e && (v->buf[s] == ' ' || v->buf[s] == '\n' || v->buf[s] == '\t')) ++s;
    while (e > s && (v->buf[e - 1] == ' ' || v->buf[e - 1] == '\n' || v->buf[e - 1] == '\t')) --e;
    memmove(v->buf, v->buf + s, e - s);
    v->len = e - s;
    v->buf[v->len] = 0;
}

int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Quoted scalar starting at s[0] (the quote) and possibly continuing on the following lines. Returns the offset of
// the line after the closing quote.
u32 parse_quoted(const char* t, u32 end, u32 pos, Val* v) {
    const char q = t[pos];
    u32 i = pos + 1;
    bool line_start = false;
    while (i < end) {
        const char c = t[i];
        if (c == '\r') { ++i; continue; }
        if (c == '\n') {    // line folding: a break inside quotes becomes a space
            if (v->len && v->buf[v->len - 1] != ' ') val_put(v, " ", 1);
            line_start = true;
            ++i;
            continue;
        }
        if (line_start && is_blank(c)) { ++i; continue; }
        line_start = false;
        if (c == q) {
            if (q == '\'' && i + 1 < end && t[i + 1] == '\'') {
                val_put(v, "'", 1);
                i += 2;
                continue;
            }
            ++i;
            break;
        }
        if (q == '"' && c == '\\' && i + 1 < end) {
            const char e = t[i + 1];
            i += 2;
            switch (e) {
            case 'n': val_put(v, "\n", 1); break;
            case 't': val_put(v, "\t", 1); break;
            case '"': val_put(v, "\"", 1); break;
            case '\\': val_put(v, "\\", 1); break;
            case '/': val_put(v, "/", 1); break;
            case 'u': {
                u32 cp = 0, k = 0;
                for (; k < 4 && i + k < end && hex_val(t[i + k]) >= 0; ++k) cp = cp * 16 + (u32)hex_val(t[i + k]);
                i += k;
                char b[4];
                val_put(v, b, utf8_encode(k == 4 ? cp : 0xFFFD, b));
                break;
            }
            default: val_put(v, &e, 1); break;
            }
            continue;
        }
        val_put(v, &c, 1);
        ++i;
    }
    const char* nl = (const char*)memchr(t + i, '\n', end - i);
    return nl ? (u32)(nl - t) + 1 : end;
}

// Block scalar lines (more indented than the key) after `pos`. Returns the offset of the first line after it.
u32 parse_block(const char* t, u32 end, u32 pos, bool literal, Val* v) {
    u32 block_indent = 0;
    bool first = true, pending_blank = false;
    while (pos < end) {
        const Line l = line_at(t, end, pos);
        if (is_fence(l)) break;
        const u32 ind = indent_of(l);
        if (ind == l.len) {         // blank line
            pending_blank = true;
            pos = l.next;
            continue;
        }
        if (ind == 0) break;
        if (first) block_indent = ind;
        if (ind < block_indent) break;
        if (!first) {
            if (literal) val_put(v, pending_blank ? "\n\n" : "\n", pending_blank ? 2 : 1);
            else val_put(v, pending_blank ? "\n" : " ", 1);
        }
        val_put(v, l.s + block_indent, l.len - block_indent);
        first = pending_blank = false;
        pos = l.next;
    }
    return pos;
}

// Plain scalar: the rest of the key's line plus more-indented continuation lines, joined with spaces.
u32 parse_plain(const char* t, u32 end, const char* s, u32 n, u32 pos, Val* v) {
    for (u32 i = 0; i < n; ++i) {   // " #" starts a comment
        if (s[i] == '#' && i && is_blank(s[i - 1])) {
            n = i;
            break;
        }
    }
    val_put(v, s, n);
    while (pos < end) {
        const Line l = line_at(t, end, pos);
        const u32 ind = indent_of(l);
        if (is_fence(l) || ind == 0 || ind == l.len) break;
        if (v->len) val_put(v, " ", 1);
        val_put(v, l.s + ind, l.len - ind);
        pos = l.next;
    }
    return pos;
}
}  // namespace

bool skill_parse_frontmatter(const char* text, u32 len, SkillMeta* out) {
    *out = {};
    u32 pos = 0;
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) pos = 3;
    const u32 end = len < pos + SKILL_FRONTMATTER_MAX ? len : pos + SKILL_FRONTMATTER_MAX;
    Line l = line_at(text, end, pos);
    if (l.len != 3 || memcmp(l.s, "---", 3)) return false;
    pos = l.next;
    while (pos < end) {
        l = line_at(text, end, pos);
        if (is_fence(l)) {
            out->body_offset = l.next;
            if (l.next == end && end < len) return false;   // fence line cut by the limit
            return true;
        }
        pos = l.next;
        if (!l.len || indent_of(l) || l.s[0] == '#') continue;
        const char* colon = (const char*)memchr(l.s, ':', l.len);
        if (!colon) continue;
        u32 klen = (u32)(colon - l.s);
        while (klen && is_blank(l.s[klen - 1])) --klen;
        const char* vs = colon + 1;
        u32 vn = l.len - (u32)(vs - l.s);
        while (vn && is_blank(*vs)) { ++vs; --vn; }
        char scratch[SKILL_DESC_CAP];
        Val v = { scratch, sizeof(scratch), 0 };
        scratch[0] = 0;
        if (vn && (*vs == '"' || *vs == '\'')) {
            pos = parse_quoted(text, end, (u32)(vs - text), &v);
        } else if (vn && (*vs == '|' || *vs == '>')) {
            pos = parse_block(text, end, pos, *vs == '|', &v);
        } else {
            pos = parse_plain(text, end, vs, vn, pos, &v);
        }
        val_trim(&v);
        if (klen == 4 && !memcmp(l.s, "name", 4)) str_copy(out->name, sizeof(out->name), scratch);
        else if (klen == 11 && !memcmp(l.s, "description", 11)) str_copy(out->description, sizeof(out->description), scratch);
    }
    return false;
}

bool skill_name_ok(const char* name) {
    const u32 n = (u32)strlen(name);
    if (!n || n > 64 || name[0] == '-' || name[n - 1] == '-') return false;
    for (u32 i = 0; i < n; ++i) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return true;
}

void skills_free(SkillList* list) { vec_free(&list->items); }

const Skill* skill_find(const SkillList* list, const char* name) {
    for (u32 i = 0; i < list->items.count; ++i)
        if (str_ieq(list->items.data[i].name, name)) return &list->items.data[i];
    return nullptr;
}

void skills_index_text(const SkillList* list, Vec<char>* out, u32 max_bytes, bool with_paths) {
    if (!list->items.count) return;
    if (!max_bytes) max_bytes = 8 * 1024;
    constexpr u32 DESC_MAX = 160;
    const u32 start = out->count;
    for (u32 i = 0; i < list->items.count; ++i) {
        const Skill* s = &list->items.data[i];
        const u32 before = out->count;
        char desc[SKILL_DESC_CAP];
        u32 dlen = 0;
        for (const char* p = s->description; *p && dlen + 1 < sizeof(desc); ++p) {    // one line
            const char c = (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p;
            if (c == ' ' && (!dlen || desc[dlen - 1] == ' ')) continue;
            desc[dlen++] = c;
        }
        while (dlen && desc[dlen - 1] == ' ') --dlen;
        bool cut = false;
        if (dlen > DESC_MAX) {
            cut = true;
            u32 n = DESC_MAX;
            while (n && ((u8)desc[n] & 0xC0) == 0x80) --n;     // UTF-8 boundary
            u32 sp = n;
            while (sp > DESC_MAX / 2 && desc[sp - 1] != ' ') --sp;
            if (sp > DESC_MAX / 2) {
                n = sp;
                while (n && desc[n - 1] == ' ') --n;
            }
            dlen = n;
        }
        if (with_paths && s->dir[0]) {
            char path[SKILL_PATH_CAP + 16];
            str_copy(path, sizeof(path), s->dir);
            str_append(path, sizeof(path), "/SKILL.md");
            for (char* p = path; *p; ++p)
                if (*p == '\\') *p = '/';
            buf_printf(out, "- %s (%s): ", s->name, path);
        } else {
            buf_printf(out, "- %s: ", s->name);
        }
        buf_append(out, desc, dlen);
        if (cut) buf_append(out, "\xE2\x80\xA6", 3);
        buf_append(out, "\n", 1);
        if (out->count - start > max_bytes) {
            out->count = before;
            buf_printf(out, "- (%u more skills not listed)\n", list->items.count - i);
            break;
        }
    }
}
