// Ini text <-> IniDoc (format in ini.h). Pure: no Win32, unit-tested with strings.
#include "config/ini.h"
#include "core/json.h"
#include "core/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct Span {
    const char* p;
    u32 n;
};
}  // namespace

static bool is_blank(char ch) { return ch == ' ' || ch == '\t'; }

static Span trim(Span s) {
    while (s.n && (is_blank(s.p[0]) || s.p[0] == '\r')) ++s.p, --s.n;
    while (s.n && (is_blank(s.p[s.n - 1]) || s.p[s.n - 1] == '\r')) --s.n;
    return s;
}

static bool ieq(const char* a, const char* b) { return str_ieq(a, b); }

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Appends s + NUL to the doc's string buffer; returns its offset (INI_NONE when out of memory).
static u32 add_str(IniDoc* d, const char* s, u32 n) {
    const u32 off = d->strs.count;
    if (!vec_append(&d->strs, s, n) || !vec_push(&d->strs, '\0')) return INI_NONE;
    return off;
}

// Unescaped value (see ini.h) appended to the string buffer.
static u32 add_value(IniDoc* d, Span v) {
    if (v.n < 2 || v.p[0] != '"' || v.p[v.n - 1] != '"') return add_str(d, v.p, v.n);
    const u32 off = d->strs.count;
    const char* p = v.p + 1;
    const u32 n = v.n - 2;
    for (u32 i = 0; i < n; ++i) {
        char ch = p[i];
        if (ch == '\\' && i + 1 < n) {
            const char e = p[i + 1];
            int h1, h2;
            if (e == '\\' || e == '"') { ch = e; ++i; }
            else if (e == 'n') { ch = '\n'; ++i; }
            else if (e == 'r') { ch = '\r'; ++i; }
            else if (e == 't') { ch = '\t'; ++i; }
            else if (e == 'x' && i + 3 < n && (h1 = hex_digit(p[i + 2])) >= 0 && (h2 = hex_digit(p[i + 3])) >= 0 && (h1 | h2)) {
                ch = (char)(h1 * 16 + h2);
                i += 3;
            }
        }
        if (!vec_push(&d->strs, ch)) return INI_NONE;
    }
    if (!vec_push(&d->strs, '\0')) return INI_NONE;
    return off;
}

static bool add_section(IniDoc* d, Span name) {
    const u32 off = add_str(d, name.p, name.n);
    IniSection* s = off == INI_NONE ? nullptr : vec_push(&d->sections);
    if (!s) return false;
    s->name = off;
    s->first = d->entries.count;
    return true;
}

static bool parse_line(IniDoc* d, Span line) {
    line = trim(line);
    if (!line.n || line.p[0] == ';' || line.p[0] == '#') return true;
    if (line.p[0] == '[') {
        u32 close = 1;
        while (close < line.n && line.p[close] != ']') ++close;
        return add_section(d, trim(Span{ line.p + 1, close - 1 }));
    }
    u32 eq = 0;
    while (eq < line.n && line.p[eq] != '=') ++eq;
    if (eq == line.n) return true;
    const Span key = trim(Span{ line.p, eq });
    if (!key.n) return true;
    if (!d->sections.count && !add_section(d, Span{ "", 0 })) return false;
    const u32 k = add_str(d, key.p, key.n);
    const u32 v = k == INI_NONE ? INI_NONE : add_value(d, trim(Span{ line.p + eq + 1, line.n - eq - 1 }));
    IniEntry* e = v == INI_NONE ? nullptr : vec_push(&d->entries);
    if (!e) return false;
    e->key = k;
    e->value = v;
    ++d->sections.data[d->sections.count - 1].count;
    return true;
}

bool ini_parse(IniDoc* d, const char* text, u64 len) {
    d->sections.count = 0;
    d->entries.count = 0;
    d->strs.count = 0;
    if (!text) return true;
    if (len >= 3 && (u8)text[0] == 0xEF && (u8)text[1] == 0xBB && (u8)text[2] == 0xBF) {
        text += 3;
        len -= 3;
    }
    u64 start = 0;
    for (u64 i = 0; i <= len; ++i) {
        if (i < len && text[i] != '\n') continue;
        const u64 n = i - start;
        if (n <= INI_LINE_MAX && !parse_line(d, Span{ text + start, (u32)n })) return false;
        start = i + 1;
    }
    return true;
}

void ini_free(IniDoc* d) {
    vec_free(&d->sections);
    vec_free(&d->entries);
    vec_free(&d->strs);
}

u32 ini_section(const IniDoc* d, const char* name, u32 after) {
    for (u32 i = after == INI_NONE ? 0 : after + 1; i < d->sections.count; ++i)
        if (ieq(ini_section_name(d, i), name)) return i;
    return INI_NONE;
}

u32 ini_next(const IniDoc* d, u32 sec, const char* key, u32 after) {
    if (sec >= d->sections.count) return INI_NONE;
    const IniSection* s = &d->sections.data[sec];
    u32 i = after == INI_NONE || after < s->first ? s->first : after + 1;
    for (; i < s->first + s->count; ++i)
        if (ieq(ini_key(d, i), key)) return i;
    return INI_NONE;
}

static u32 find_last(const IniDoc* d, u32 sec, const char* key) {
    if (sec >= d->sections.count) return INI_NONE;
    const IniSection* s = &d->sections.data[sec];
    for (u32 i = s->first + s->count; i-- > s->first;)
        if (ieq(ini_key(d, i), key)) return i;
    return INI_NONE;
}

bool ini_has(const IniDoc* d, u32 sec, const char* key) { return find_last(d, sec, key) != INI_NONE; }

const char* ini_get(const IniDoc* d, u32 sec, const char* key, const char* def) {
    const u32 e = find_last(d, sec, key);
    return e == INI_NONE ? def : ini_value(d, e);
}

bool ini_parse_bool(const char* v, bool* out) {
    if (ieq(v, "1") || ieq(v, "true") || ieq(v, "yes") || ieq(v, "on")) { *out = true; return true; }
    if (ieq(v, "0") || ieq(v, "false") || ieq(v, "no") || ieq(v, "off")) { *out = false; return true; }
    return false;
}

bool ini_parse_i64(const char* v, i64* out) {
    u32 i = 0;
    bool neg = false;
    if (v[i] == '-' || v[i] == '+') neg = v[i++] == '-';
    u64 x;
    if (v[i] == '-' || v[i] == '+' || !ini_parse_u64(v + i, &x) || x > (u64)INT64_MAX) return false;
    *out = neg ? -(i64)x : (i64)x;
    return true;
}

bool ini_parse_u64(const char* v, u64* out) {
    if (!*v) return false;
    u64 x = 0;
    for (; *v; ++v) {
        if (*v < '0' || *v > '9') return false;
        const u64 digit = (u64)(*v - '0');
        if (x > (UINT64_MAX - digit) / 10) return false;
        x = x * 10 + digit;
    }
    *out = x;
    return true;
}

bool ini_parse_f32(const char* v, f32* out) {
    if (!*v) return false;
    char* end = nullptr;
    const f64 x = strtod(v, &end);
    if (!end || *end || !(x > -1e30 && x < 1e30)) return false;      // also rejects NaN / inf
    *out = (f32)x;
    return true;
}

bool ini_get_bool(const IniDoc* d, u32 sec, const char* key, bool def) {
    bool b;
    return ini_parse_bool(ini_get(d, sec, key), &b) ? b : def;
}

i64 ini_get_i64(const IniDoc* d, u32 sec, const char* key, i64 def, i64 lo, i64 hi) {
    i64 x;
    if (!ini_parse_i64(ini_get(d, sec, key), &x)) return def;
    return x < lo ? lo : x > hi ? hi : x;
}

u64 ini_get_u64(const IniDoc* d, u32 sec, const char* key, u64 def) {
    u64 x;
    return ini_parse_u64(ini_get(d, sec, key), &x) ? x : def;
}

f32 ini_get_f32(const IniDoc* d, u32 sec, const char* key, f32 def, f32 lo, f32 hi) {
    f32 x;
    if (!ini_parse_f32(ini_get(d, sec, key), &x)) return def;
    return x < lo ? lo : x > hi ? hi : x;
}

void ini_get_str(const IniDoc* d, u32 sec, const char* key, char* out, u32 cap) {
    const u32 e = find_last(d, sec, key);
    if (e != INI_NONE) str_copy(out, cap, ini_value(d, e));
}

// ---- writer ----

static void put(Vec<char>* out, const char* s) { buf_append(out, s, (u32)strlen(s)); }

static bool needs_quotes(const char* v, u32 n) {
    if (!n) return false;
    if (is_blank(v[0]) || is_blank(v[n - 1]) || v[0] == '"') return true;
    for (u32 i = 0; i < n; ++i)
        if ((u8)v[i] < 0x20) return true;
    return false;
}

void ini_put_section(Vec<char>* out, const char* name) {
    if (out->count) put(out, "\r\n");
    put(out, "[");
    put(out, name);
    put(out, "]\r\n");
}

void ini_put_n(Vec<char>* out, const char* key, const char* v, u32 n) {
    put(out, key);
    put(out, "=");
    if (!needs_quotes(v, n)) {
        buf_append(out, v, n);
    } else {
        put(out, "\"");
        for (u32 i = 0; i < n; ++i) {
            const u8 ch = (u8)v[i];
            if (ch == '\\') put(out, "\\\\");
            else if (ch == '"') put(out, "\\\"");
            else if (ch == '\n') put(out, "\\n");
            else if (ch == '\r') put(out, "\\r");
            else if (ch == '\t') put(out, "\\t");
            else if (ch < 0x20) buf_printf(out, "\\x%02X", ch);
            else buf_append(out, (const char*)&v[i], 1);
        }
        put(out, "\"");
    }
    put(out, "\r\n");
}

void ini_put(Vec<char>* out, const char* key, const char* v) {
    if (!v) v = "";
    ini_put_n(out, key, v, (u32)strlen(v));
}

void ini_put_u64(Vec<char>* out, const char* key, u64 v) { buf_printf(out, "%s=%llu\r\n", key, (unsigned long long)v); }
void ini_put_i64(Vec<char>* out, const char* key, i64 v) { buf_printf(out, "%s=%lld\r\n", key, (long long)v); }
void ini_put_bool(Vec<char>* out, const char* key, bool v) { buf_printf(out, "%s=%d\r\n", key, v ? 1 : 0); }

void ini_put_f32(Vec<char>* out, const char* key, f32 v) {
    char buf[64];
    for (int prec = 1; prec <= 9; ++prec) {
        snprintf(buf, sizeof(buf), "%.*g", prec, (f64)v);
        if ((f32)strtod(buf, nullptr) == v) break;
    }
    ini_put(out, key, buf);
}

void ini_put_comment(Vec<char>* out, const char* text) {
    put(out, "; ");
    for (const char* p = text; *p; ++p) {
        const char ch = *p == '\r' || *p == '\n' ? ' ' : *p;
        buf_append(out, &ch, 1);
    }
    put(out, "\r\n");
}
