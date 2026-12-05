// Highlighter modes that aren't programming languages (text/highlight_internal.h): markup (HTML / XML), config
// files (YAML / TOML / INI), unified diffs and markdown source.
#include "text/highlight_internal.h"
#include <string.h>

static u32 line_end(const char* t, u32 len, u32 i) {
    const char* nl = (const char*)memchr(t + i, '\n', len - i);
    return nl ? (u32)(nl - t) : len;
}

static bool lit(const char* t, u32 len, u32 i, const char* s) {
    const u32 n = (u32)strlen(s);
    return i + n <= len && !memcmp(t + i, s, n);
}

static u32 find(const char* t, u32 len, u32 i, const char* s) {
    const u32 n = (u32)strlen(s);
    for (; i + n <= len; ++i)
        if (t[i] == s[0] && !memcmp(t + i, s, n)) return i + n;
    return len;
}

static bool name_char(char c) {
    return ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == ':' ||
           c == '.' || (u8)c >= 0x80;
}

// ---- markup --------------------------------------------------------------------------------------------

bool hl_markup(const char* t, u32 len, Vec<HlSpan>* out) {
    bool ok = true;
    u32 i = 0;
    while (i < len && ok) {
        if (lit(t, len, i, "<!--")) {
            const u32 e = find(t, len, i + 4, "-->");
            ok = hl_push(out, i, e - i, HL_COMMENT);
            i = e;
        } else if (lit(t, len, i, "<?") || lit(t, len, i, "<!")) {
            const u32 e = find(t, len, i + 2, ">");
            ok = hl_push(out, i, e - i, HL_META);
            i = e;
        } else if (t[i] == '<' && i + 1 < len && (name_char(t[i + 1]) || t[i + 1] == '/')) {
            u32 k = i + 1;
            if (t[k] == '/') ++k;
            while (k < len && name_char(t[k])) ++k;
            ok = hl_push(out, i, k - i, HL_TAG);
            while (k < len && ok && t[k] != '>') {      // attributes
                if (t[k] == '"' || t[k] == '\'') {
                    const char q = t[k];
                    u32 e = k + 1;
                    while (e < len && t[e] != q) ++e;
                    if (e < len) ++e;
                    ok = hl_push(out, k, e - k, HL_STRING);
                    k = e;
                } else if (name_char(t[k])) {
                    u32 e = k;
                    while (e < len && name_char(t[e])) ++e;
                    ok = hl_push(out, k, e - k, HL_ATTR);
                    k = e;
                } else if (t[k] == '/' || t[k] == '=') {
                    ok = hl_push(out, k, 1, t[k] == '/' ? HL_TAG : HL_PUNCT);
                    ++k;
                } else {
                    ++k;
                }
            }
            if (k < len) {
                ok = ok && hl_push(out, k, 1, HL_TAG);
                ++k;
            }
            i = k;
        } else if (t[i] == '&') {
            u32 e = i + 1;
            while (e < len && e - i < 12 && (name_char(t[e]) || t[e] == '#')) ++e;
            if (e < len && t[e] == ';') {
                ok = hl_push(out, i, e + 1 - i, HL_NUMBER);
                i = e + 1;
            } else {
                ++i;
            }
        } else {
            ++i;
        }
    }
    return ok;
}

// ---- config --------------------------------------------------------------------------------------------

static void value(const HlLangDef* def, const char* t, u32 b, u32 e, Vec<HlSpan>* out, bool* ok) {
    u32 i = b;
    while (i < e && *ok) {
        const char c = t[i];
        if (c == '#' && (i == b || t[i - 1] == ' ')) {
            *ok = hl_push(out, i, e - i, HL_COMMENT);
            return;
        }
        if (c == '"' || c == '\'') {
            u32 k = i + 1;
            while (k < e && t[k] != c) k += (t[k] == '\\' && c == '"' && k + 1 < e) ? 2 : 1;
            if (k < e) ++k;
            *ok = hl_push(out, i, k - i, HL_STRING);
            i = k;
            continue;
        }
        if ((c >= '0' && c <= '9') || ((c == '-' || c == '+') && i + 1 < e && t[i + 1] >= '0' && t[i + 1] <= '9')) {
            u32 k = i + 1;
            while (k < e && (name_char(t[k]) || t[k] == '+')) ++k;
            *ok = hl_push(out, i, k - i, HL_NUMBER);
            i = k;
            continue;
        }
        if (name_char(c)) {
            u32 k = i;
            while (k < e && name_char(t[k])) ++k;
            if (hl_in_list(def->consts, t + i, k - i, true)) *ok = hl_push(out, i, k - i, HL_NUMBER);
            i = k;
            continue;
        }
        if (strchr("[]{},&*|>!", c)) *ok = hl_push(out, i, 1, HL_PUNCT);
        ++i;
    }
}

bool hl_config(const HlLangDef* def, const char* t, u32 len, Vec<HlSpan>* out) {
    bool ok = true;
    u32 i = 0;
    while (i < len && ok) {
        const u32 e = line_end(t, len, i);
        u32 b = i;
        while (b < e && (t[b] == ' ' || t[b] == '\t')) ++b;
        if (b < e) {
            const char c = t[b];
            if (c == '#' || (c == ';' && def->lang == HL_INI)) {
                ok = hl_push(out, b, e - b, HL_COMMENT);
            } else if (def->lang == HL_YAML && (lit(t, len, b, "---") || lit(t, len, b, "..."))) {
                ok = hl_push(out, b, e - b, HL_META);
            } else if (c == '[' && def->lang != HL_YAML) {
                u32 k = b;
                while (k < e && t[k] != ']') ++k;
                ok = hl_push(out, b, (k < e ? k + 1 : e) - b, HL_HEADING);
            } else {
                u32 k = b;
                if (def->lang == HL_YAML && c == '-' && b + 1 < e && t[b + 1] == ' ') {
                    ok = hl_push(out, b, 1, HL_PUNCT);
                    k = b + 2;
                    while (k < e && t[k] == ' ') ++k;
                }
                const char sep = def->lang == HL_YAML ? ':' : '=';
                u32 s = k;      // key (bare or quoted) followed by the separator
                if (s < e && (t[s] == '"' || t[s] == '\'')) {
                    const char q = t[s++];
                    while (s < e && t[s] != q) ++s;
                    if (s < e) ++s;
                } else {
                    while (s < e && t[s] != sep && t[s] != '#' && !(def->lang != HL_YAML && t[s] == ':')) ++s;
                    if (def->lang == HL_INI && s < e && t[s] == ':') s = e;
                }
                u32 ke = s;
                while (ke > k && t[ke - 1] == ' ') --ke;
                u32 sp = s;
                while (sp < e && t[sp] == ' ') ++sp;
                if (sp < e && t[sp] == sep && ke > k && (sep != ':' || sp + 1 == e || t[sp + 1] == ' ')) {
                    ok = ok && hl_push(out, k, ke - k, HL_ATTR) && hl_push(out, sp, 1, HL_PUNCT);
                    value(def, t, sp + 1, e, out, &ok);
                } else {
                    value(def, t, k, e, out, &ok);
                }
            }
        }
        i = e + 1;
    }
    return ok;
}

// ---- diff ----------------------------------------------------------------------------------------------

bool hl_diff(const char* t, u32 len, Vec<HlSpan>* out) {
    bool ok = true;
    u32 i = 0;
    while (i < len && ok) {
        const u32 e = line_end(t, len, i);
        u8 cls = HL_TEXT;
        if (lit(t, len, i, "+++") || lit(t, len, i, "---") || lit(t, len, i, "diff ") || lit(t, len, i, "index ")) cls = HL_META;
        else if (lit(t, len, i, "@@")) cls = HL_HEADING;
        else if (i < e && t[i] == '+') cls = HL_ADDED;
        else if (i < e && t[i] == '-') cls = HL_REMOVED;
        else if (i < e && t[i] == '\\') cls = HL_COMMENT;
        ok = hl_push(out, i, e - i, cls);
        i = e + 1;
    }
    return ok;
}

// ---- markdown source -----------------------------------------------------------------------------------

bool hl_markdown(const char* t, u32 len, Vec<HlSpan>* out) {
    bool ok = true, in_fence = false;
    u32 i = 0;
    while (i < len && ok) {
        const u32 e = line_end(t, len, i);
        u32 b = i;
        while (b < e && t[b] == ' ') ++b;
        if (lit(t, len, b, "```") || lit(t, len, b, "~~~")) {
            in_fence = !in_fence;
            ok = hl_push(out, b, e - b, HL_META);
        } else if (in_fence) {
            ok = hl_push(out, i, e - i, HL_STRING);
        } else if (b < e && t[b] == '#') {
            ok = hl_push(out, b, e - b, HL_HEADING);
        } else if (b < e && t[b] == '>') {
            ok = hl_push(out, b, e - b, HL_COMMENT);
        } else {
            u32 k = b;
            if (b + 1 < e && (t[b] == '-' || t[b] == '*' || t[b] == '+') && t[b + 1] == ' ') {
                ok = hl_push(out, b, 1, HL_PUNCT);
                k = b + 2;
            }
            u32 bracket_end = 0;    // where the last '[' scan stopped (']' or e): no ']' before it, so "[[[[..." is linear
            while (k < e && ok) {
                const char c = t[k];
                if (c == '`') {
                    u32 q = k + 1;
                    while (q < e && t[q] != '`') ++q;
                    if (q < e) ++q;
                    ok = hl_push(out, k, q - k, HL_STRING);
                    k = q;
                } else if ((c == '*' || c == '_') && k + 1 < e && t[k + 1] == c) {
                    const char d[3] = { c, c, 0 };
                    u32 q = k + 2;
                    while (q + 1 < e && !(t[q] == d[0] && t[q + 1] == d[1])) ++q;
                    q = q + 1 < e ? q + 2 : e;
                    ok = hl_push(out, k, q - k, HL_KEYWORD);
                    k = q;
                } else if (c == '[') {
                    u32 q = k + 1;
                    if (q < bracket_end) q = bracket_end;
                    while (q < e && t[q] != ']') ++q;
                    bracket_end = q;
                    if (q + 1 < e && t[q + 1] == '(') {
                        while (q < e && t[q] != ')') ++q;
                        if (q < e) ++q;
                        ok = hl_push(out, k, q - k, HL_ATTR);
                        k = q;
                    } else {
                        ++k;
                    }
                } else {
                    ++k;
                }
            }
        }
        i = e + 1;
    }
    return ok;
}
