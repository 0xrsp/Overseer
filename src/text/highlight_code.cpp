// Highlighter for programming languages (text/highlight_internal.h): one linear scanner driven by the language
// row's flags and word lists. Multi-line comments / strings work because a code block is tokenized as a whole.
#include "text/highlight_internal.h"
#include <string.h>

namespace {
struct Scan {
    const HlLangDef* def;
    const char* t;
    u32 len;
    Vec<HlSpan>* out;
    bool ok;
    u32 brace_depth;        // CSS
};
}  // namespace

static bool has(const Scan* s, u32 f) { return (s->def->flags & f) != 0; }
static bool is_alpha(char c) { return ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || c == '_' || (u8)c >= 0x80; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool starts(const Scan* s, u32 i, const char* lit) {
    const u32 n = (u32)strlen(lit);
    return i + n <= s->len && !memcmp(s->t + i, lit, n);
}

static void push(Scan* s, u32 b, u32 e, u8 cls) {
    if (!hl_push(s->out, b, e - b, cls)) s->ok = false;
}

static bool ident_char(const Scan* s, char c) {
    return is_alpha(c) || is_digit(c) || (c == '$' && has(s, HF_DOLLAR_IDENT)) || (c == '-' && has(s, HF_DASH_IDENT));
}

static u32 line_end(const Scan* s, u32 i) {
    const char* nl = (const char*)memchr(s->t + i, '\n', s->len - i);
    return nl ? (u32)(nl - s->t) : s->len;
}

static u32 find(const Scan* s, u32 i, const char* lit) {
    const u32 n = (u32)strlen(lit);
    for (; i + n <= s->len; ++i)
        if (s->t[i] == lit[0] && !memcmp(s->t + i, lit, n)) return i + n;
    return s->len;
}

// String body after the opening quote at i. Single-line unless `multi`. Returns the end (after the closing quote).
static u32 string_end(const Scan* s, u32 i, char q, bool multi, bool escapes) {
    u32 k = i + 1;
    while (k < s->len) {
        const char c = s->t[k];
        if (escapes && c == '\\' && k + 1 < s->len) { k += 2; continue; }
        if (c == q) return k + 1;
        if (c == '\n' && !multi) return k;
        ++k;
    }
    return s->len;
}

static bool at_word_start(const Scan* s, u32 i) {
    return i == 0 || s->t[i - 1] == ' ' || s->t[i - 1] == '\t' || s->t[i - 1] == '\n' || s->t[i - 1] == '(' ||
           s->t[i - 1] == ';' || s->t[i - 1] == '|' || s->t[i - 1] == '{';
}

static bool at_line_start(const Scan* s, u32 i) {
    while (i > 0 && (s->t[i - 1] == ' ' || s->t[i - 1] == '\t')) --i;
    return i == 0 || s->t[i - 1] == '\n';
}

static u32 skip_spaces(const Scan* s, u32 i) {
    while (i < s->len && (s->t[i] == ' ' || s->t[i] == '\t')) ++i;
    return i;
}

static void word(Scan* s, u32 b, u32 e) {
    const char* w = s->t + b;
    const u32 n = e - b;
    const bool nocase = has(s, HF_NOCASE);
    const u32 after = skip_spaces(s, e);
    const char next = after < s->len ? s->t[after] : 0;
    u8 cls = HL_TEXT;
    if (has(s, HF_JSON_KEYS)) cls = hl_in_list(s->def->consts, w, n, false) ? HL_NUMBER : HL_TEXT;
    else if (hl_in_list(s->def->keywords, w, n, nocase)) cls = HL_KEYWORD;
    else if (hl_in_list(s->def->consts, w, n, nocase)) cls = HL_NUMBER;
    else if (hl_in_list(s->def->types, w, n, nocase)) cls = HL_TYPE;
    else if (has(s, HF_CSS)) cls = s->brace_depth ? (next == ':' ? HL_ATTR : HL_TEXT) : HL_TAG;
    else if (has(s, HF_LIFETIME) && next == '!' && (after + 1 >= s->len || s->t[after + 1] != '=')) cls = HL_FUNCTION;
    else if (next == '(') cls = HL_FUNCTION;
    else if (has(s, HF_DASH_IDENT) && has(s, HF_NOCASE) && memchr(w, '-', n) && (w[0] >= 'A' && w[0] <= 'Z')) cls = HL_FUNCTION;
    else if (has(s, HF_UPPER_TYPE) && w[0] >= 'A' && w[0] <= 'Z' && n > 1) {
        bool all_caps = true;       // ALL_CAPS reads as a constant
        for (u32 k = 0; k < n; ++k)
            if (w[k] >= 'a' && w[k] <= 'z') all_caps = false;
        cls = all_caps ? HL_NUMBER : HL_TYPE;
    }
    push(s, b, e, cls);
}

static u32 number_end(const Scan* s, u32 i) {
    u32 k = i;
    while (k < s->len) {
        const char c = s->t[k];
        if (is_digit(c) || is_alpha(c) || c == '.' || c == '\'') {
            if ((c == 'e' || c == 'E' || c == 'p' || c == 'P') && k + 1 < s->len && (s->t[k + 1] == '+' || s->t[k + 1] == '-') &&
                !(k > i + 1 && (s->t[i + 1] == 'x' || s->t[i + 1] == 'X') && (c == 'e' || c == 'E')))
                k += 2;
            else
                ++k;
            continue;
        }
        break;
    }
    return k;
}

static bool is_punct(char c) { return c && strchr("{}[]()<>;,.:=+-*/%&|^!~?@#\\", c) != nullptr; }

bool hl_code(const HlLangDef* def, const char* t, u32 len, Vec<HlSpan>* out) {
    Scan sc = { def, t, len, out, true, 0 };
    Scan* s = &sc;
    u32 i = 0;
    while (i < len && s->ok) {
        const char c = t[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { ++i; continue; }
        // Comments.
        if (has(s, HF_SLASH_COMMENT) && starts(s, i, "/*")) { const u32 e = find(s, i + 2, "*/"); push(s, i, e, HL_COMMENT); i = e; continue; }
        if (has(s, HF_SLASH_COMMENT) && starts(s, i, "//")) { const u32 e = line_end(s, i); push(s, i, e, HL_COMMENT); i = e; continue; }
        if (has(s, HF_PS_BLOCK) && starts(s, i, "<#")) { const u32 e = find(s, i + 2, "#>"); push(s, i, e, HL_COMMENT); i = e; continue; }
        if (has(s, HF_DASH_COMMENT) && starts(s, i, "--")) { const u32 e = line_end(s, i); push(s, i, e, HL_COMMENT); i = e; continue; }
        if (c == '#' && has(s, HF_PREPROC) && at_line_start(s, i)) {
            u32 e = line_end(s, i);
            while (e > i && e < len && t[e - 1] == '\\') e = line_end(s, e + 1);   // continued directive
            u32 w = skip_spaces(s, i + 1);
            while (w < e && is_alpha(t[w])) ++w;
            push(s, i, w, HL_PREPROC);
            const u32 a = skip_spaces(s, w);    // #include <x> / "x"
            if (a < e && (t[a] == '<' || t[a] == '"')) {
                const char close = t[a] == '<' ? '>' : '"';
                u32 k = a + 1;
                while (k < e && t[k] != close) ++k;
                push(s, a, k < e ? k + 1 : e, HL_STRING);
                i = k < e ? k + 1 : e;
            } else {
                i = w;
            }
            continue;
        }
        if (c == '#' && has(s, HF_HASH_COMMENT) && (at_word_start(s, i) || !has(s, HF_DOLLAR_VAR))) {
            const u32 e = line_end(s, i);
            push(s, i, e, HL_COMMENT);
            i = e;
            continue;
        }
        if (c == '#' && has(s, HF_HASH_COMMENT)) { ++i; continue; }     // mid-word '#' in a shell word
        if (c == '#' && has(s, HF_CSS)) {       // #id selector or #hex color
            u32 e = i + 1;
            while (e < len && ident_char(s, t[e])) ++e;
            push(s, i, e, s->brace_depth ? HL_NUMBER : HL_TAG);
            i = e;
            continue;
        }
        // Strings.
        if (has(s, HF_TRIPLE) && (starts(s, i, "\"\"\"") || starts(s, i, "'''"))) {
            const char q[4] = { c, c, c, 0 };
            const u32 e = find(s, i + 3, q);
            push(s, i, e, HL_STRING);
            i = e;
            continue;
        }
        if (has(s, HF_VERBATIM) && c == '@' && i + 1 < len && t[i + 1] == '"') {
            u32 k = i + 2;
            while (k < len && !(t[k] == '"' && !(k + 1 < len && t[k + 1] == '"'))) k += t[k] == '"' ? 2 : 1;
            const u32 e = k < len ? k + 1 : len;
            push(s, i, e, HL_STRING);
            i = e;
            continue;
        }
        if (has(s, HF_LIFETIME) && c == 'r' && i + 1 < len && (t[i + 1] == '"' || t[i + 1] == '#')) {   // r"..." / r#"..."#
            u32 k = i + 1, hashes = 0;
            while (k < len && t[k] == '#' && hashes < 16) { ++k; ++hashes; }
            if (k < len && t[k] == '"') {
                char close[18] = "\"";
                for (u32 h = 0; h < hashes; ++h) close[1 + h] = '#';
                const u32 e = find(s, k + 1, close);
                push(s, i, e, HL_STRING);
                i = e;
                continue;
            }
        }
        if (c == '"' || (c == '\'' && has(s, HF_SINGLE_QUOTE)) || (c == '`' && has(s, HF_BACKTICK))) {
            const bool shell_raw = c == '\'' && has(s, HF_DOLLAR_VAR);
            const u32 e = string_end(s, i, c, c == '`' || has(s, HF_DOLLAR_VAR), !shell_raw);
            u8 cls = HL_STRING;
            if (has(s, HF_JSON_KEYS)) {
                const u32 a = skip_spaces(s, e);
                if (a < len && t[a] == ':') cls = HL_ATTR;
            }
            push(s, i, e, cls);
            i = e;
            continue;
        }
        if (c == '\'' && has(s, HF_LIFETIME)) {     // Rust: 'a' / '\n' char literal vs 'a lifetime
            if (i + 2 < len && (t[i + 2] == '\'' || t[i + 1] == '\\')) {
                const u32 e = string_end(s, i, '\'', false, true);
                push(s, i, e, HL_STRING);
                i = e;
            } else {
                u32 e = i + 1;
                while (e < len && ident_char(s, t[e])) ++e;
                push(s, i, e, HL_PREPROC);
                i = e;
            }
            continue;
        }
        // Variables, decorators, parameters.
        if (c == '$' && has(s, HF_DOLLAR_VAR)) {
            u32 e = i + 1;
            if (e < len && t[e] == '{') {
                while (e < len && t[e] != '}' && t[e] != '\n') ++e;
                if (e < len && t[e] == '}') ++e;
            } else if (e < len && (is_digit(t[e]) || strchr("?#@*!$_-", t[e]))) {
                ++e;
                while (e < len && (is_alpha(t[e]) || is_digit(t[e]) || t[e] == ':')) ++e;
            } else {
                while (e < len && (is_alpha(t[e]) || is_digit(t[e]) || t[e] == ':')) ++e;
            }
            push(s, i, e, e > i + 1 ? HL_VARIABLE : HL_PUNCT);
            i = e;
            continue;
        }
        if (c == '@' && (has(s, HF_AT_META) || has(s, HF_CSS)) && i + 1 < len && is_alpha(t[i + 1])) {
            u32 e = i + 1;
            while (e < len && (ident_char(s, t[e]) || t[e] == '.')) ++e;
            push(s, i, e, has(s, HF_CSS) ? HL_KEYWORD : HL_PREPROC);
            i = e;
            continue;
        }
        if (c == '-' && has(s, HF_DASH_PARAM) && at_word_start(s, i) && i + 1 < len && is_alpha(t[i + 1])) {
            u32 e = i + 1;
            while (e < len && (is_alpha(t[e]) || is_digit(t[e]))) ++e;
            push(s, i, e, HL_ATTR);
            i = e;
            continue;
        }
        // Numbers, words.
        if (is_digit(c) || (c == '.' && i + 1 < len && is_digit(t[i + 1]) && (i == 0 || !ident_char(s, t[i - 1])))) {
            const u32 e = number_end(s, i);
            push(s, i, e, HL_NUMBER);
            i = e;
            continue;
        }
        if (is_alpha(c) || (c == '$' && has(s, HF_DOLLAR_IDENT)) || (c == '-' && has(s, HF_CSS) && i + 1 < len && is_alpha(t[i + 1]))) {
            u32 e = i + 1;
            while (e < len && ident_char(s, t[e])) ++e;
            if (has(s, HF_STR_PREFIX) && e - i <= 2 && e < len && (t[e] == '"' || t[e] == '\'')) {
                bool prefix = true;     // r"", b'', f"", rb"" ...
                for (u32 k = i; k < e; ++k)
                    if (!strchr("rRbBfFuU", t[k])) prefix = false;
                if (prefix && !has(s, HF_LIFETIME)) {
                    const bool triple = has(s, HF_TRIPLE) && e + 2 < len && t[e + 1] == t[e] && t[e + 2] == t[e];
                    u32 end;
                    if (triple) {
                        const char q[4] = { t[e], t[e], t[e], 0 };
                        end = find(s, e + 3, q);
                    } else {
                        end = string_end(s, e, t[e], false, true);
                    }
                    push(s, i, end, HL_STRING);
                    i = end;
                    continue;
                }
            }
            word(s, i, e);
            i = e;
            continue;
        }
        if (is_punct(c)) {
            if (has(s, HF_CSS)) {
                if (c == '{') ++s->brace_depth;
                else if (c == '}' && s->brace_depth) --s->brace_depth;
            }
            push(s, i, i + 1, HL_PUNCT);
            ++i;
            continue;
        }
        ++i;
    }
    return s->ok;
}
