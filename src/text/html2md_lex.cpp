// Tolerant HTML tokenizer (html2md.h): never fails, every byte ends up in a token or is skipped as markup.
#include "text/html2md.h"
#include <string.h>

namespace {
// Elements whose content is text up to their own end tag (no tags inside).
const char* const RAW_TAGS[] = { "script", "style", "textarea", "title", "xmp", "iframe", "noembed", "noframes", "noscript" };

inline bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
inline bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
}  // namespace

bool html_name_is(const char* s, u32 len, const char* lower_name) {
    u32 i = 0;
    for (; i < len; ++i)
        if (!lower_name[i] || lower(s[i]) != lower_name[i]) return false;
    return lower_name[i] == 0;
}

void html_lex_init(HtmlLexer* lx, const char* s, u32 len) {
    *lx = {};
    lx->s = s;
    lx->len = len;
}

// Position of `needle` at or after `from` (case-sensitive), or len.
static u32 find(const HtmlLexer* lx, u32 from, const char* needle) {
    const u32 n = (u32)strlen(needle);
    for (u32 i = from; i + n <= lx->len; ++i)
        if (lx->s[i] == needle[0] && !memcmp(lx->s + i, needle, n)) return i;
    return lx->len;
}

static bool lex_raw(HtmlLexer* lx, HtmlTok* t) {
    const u32 n = (u32)strlen(lx->raw_tag);
    u32 i = lx->pos;
    for (; i < lx->len; ++i) {
        if (lx->s[i] != '<' || i + 2 + n > lx->len || lx->s[i + 1] != '/') continue;
        if (!html_name_is(lx->s + i + 2, n, lx->raw_tag)) continue;
        const u32 k = i + 2 + n;
        if (k == lx->len || is_space(lx->s[k]) || lx->s[k] == '>' || lx->s[k] == '/') break;
    }
    lx->raw_tag[0] = 0;
    if (i == lx->pos) return false;     // empty: go on with the end tag
    t->kind = HTOK_TEXT;
    t->literal = true;
    t->text = lx->s + lx->pos;
    t->len = i - lx->pos;
    lx->pos = i;
    return true;
}

static void lex_attrs(HtmlLexer* lx, HtmlTok* t) {
    const char* s = lx->s;
    u32 i = lx->pos;
    for (;;) {
        while (i < lx->len && (is_space(s[i]) || s[i] == '/')) {
            if (s[i] == '/' && i + 1 < lx->len && s[i + 1] == '>') t->self_closing = true;
            ++i;
        }
        if (i >= lx->len) break;
        if (s[i] == '>') { ++i; break; }
        const u32 name = i++;   // at least one char, even '=' or a quote
        while (i < lx->len && !is_space(s[i]) && s[i] != '/' && s[i] != '>' && s[i] != '=') ++i;
        HtmlAttr a = { s + name, i - name, "", 0 };
        u32 j = i;
        while (j < lx->len && is_space(s[j])) ++j;
        if (j < lx->len && s[j] == '=') {
            ++j;
            while (j < lx->len && is_space(s[j])) ++j;
            if (j < lx->len && (s[j] == '"' || s[j] == '\'')) {
                const char q = s[j++];
                u32 e = j;
                while (e < lx->len && s[e] != q) ++e;
                a.value = s + j;
                a.value_len = e - j;
                i = e < lx->len ? e + 1 : e;
            } else {
                u32 e = j;
                while (e < lx->len && !is_space(s[e]) && s[e] != '>') ++e;
                a.value = s + j;
                a.value_len = e - j;
                i = e;
            }
        }
        if (t->attr_count < HTML_MAX_ATTRS) t->attrs[t->attr_count++] = a;
    }
    lx->pos = i;
}

bool html_lex_next(HtmlLexer* lx, HtmlTok* t) {
    t->kind = HTOK_EOF;
    t->self_closing = t->literal = false;
    t->text = "";
    t->len = t->attr_count = 0;
    const char* s = lx->s;
    for (;;) {
        if (lx->pos >= lx->len) return false;
        if (lx->raw_tag[0] && lex_raw(lx, t)) return true;
        u32 i = lx->pos;
        if (s[i] != '<') {
            // Text up to the next '<' that starts markup.
            u32 e = i + 1;
            for (; e < lx->len; ++e) {
                if (s[e] != '<' || e + 1 >= lx->len) continue;
                const char c = s[e + 1];
                if (is_alpha(c) || c == '/' || c == '!' || c == '?') break;
            }
            t->kind = HTOK_TEXT;
            t->text = s + i;
            t->len = e - i;
            lx->pos = e;
            return true;
        }
        const char c = i + 1 < lx->len ? s[i + 1] : 0;
        if (c == '!' && i + 4 <= lx->len && !memcmp(s + i, "<!--", 4)) {
            const u32 e = find(lx, i + 4, "-->");
            lx->pos = e < lx->len ? e + 3 : lx->len;
            continue;
        }
        if (c == '!' && i + 9 <= lx->len && !memcmp(s + i, "<![CDATA[", 9)) {
            const u32 e = find(lx, i + 9, "]]>");
            t->kind = HTOK_TEXT;
            t->literal = true;
            t->text = s + i + 9;
            t->len = e - (i + 9);
            lx->pos = e < lx->len ? e + 3 : lx->len;
            if (!t->len) continue;
            return true;
        }
        if (c == '!' || c == '?' || (c == '/' && !(i + 2 < lx->len && is_alpha(s[i + 2])))) {
            const u32 e = find(lx, i + 1, ">");     // doctype, processing instruction, bogus comment
            lx->pos = e < lx->len ? e + 1 : lx->len;
            continue;
        }
        if (!is_alpha(c) && c != '/') {     // a lone '<' (also at the very end): text
            t->kind = HTOK_TEXT;
            t->text = s + i;
            t->len = 1;
            lx->pos = i + 1;
            return true;
        }
        const bool end = c == '/';
        u32 n = i + (end ? 2 : 1);
        const u32 name = n;
        while (n < lx->len && !is_space(s[n]) && s[n] != '/' && s[n] != '>') ++n;
        t->kind = end ? HTOK_END : HTOK_START;
        t->text = s + name;
        t->len = n - name;
        lx->pos = n;
        lex_attrs(lx, t);       // end tags: attributes parsed and dropped
        if (end) t->attr_count = 0;
        if (!end) {
            for (const char* r : RAW_TAGS) {
                if (html_name_is(t->text, t->len, r)) {
                    strcpy(lx->raw_tag, r);
                    break;
                }
            }
        }
        return true;
    }
}

const char* html_attr(const HtmlTok* t, const char* name, u32* len) {
    for (u32 i = 0; i < t->attr_count; ++i) {
        if (html_name_is(t->attrs[i].name, t->attrs[i].name_len, name)) {
            if (len) *len = t->attrs[i].value_len;
            return t->attrs[i].value;
        }
    }
    return nullptr;
}
