// Relative URL resolution for html2md (RFC 3986 §5.2 for the common forms).
#include "core/json.h"
#include "text/html2md.h"
#include <string.h>

namespace {
inline bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
}  // namespace

// Length of "scheme:" (including the ':') when s starts with a scheme, else 0.
static u32 scheme_len(const char* s, u32 len) {
    if (!len || !is_alpha(s[0])) return 0;
    for (u32 i = 1; i < len; ++i) {
        const char c = s[i];
        if (c == ':') return i + 1;
        if (!(is_alpha(c) || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) return 0;
    }
    return 0;
}

// Appends `path` with "." / ".." segments removed (RFC 3986 §5.2.4, simplified to segment stacking).
static void append_clean_path(Vec<char>* out, const char* p, u32 len) {
    const u32 base = out->count;
    u32 i = 0;
    while (i < len) {
        u32 e = i + 1;      // p[i] == '/'
        while (e < len && p[e] != '/') ++e;
        const char* seg = p + i + 1;
        const u32 n = e - i - 1;
        const bool last = e == len;
        if (n == 1 && seg[0] == '.') {
            if (last) buf_append(out, "/", 1);
        } else if (n == 2 && seg[0] == '.' && seg[1] == '.') {
            while (out->count > base && out->data[out->count - 1] != '/') --out->count;
            if (out->count > base) --out->count;    // the '/' before the dropped segment
            if (last) buf_append(out, "/", 1);
        } else {
            buf_append(out, p + i, e - i);
        }
        i = e;
    }
    if (out->count == base) buf_append(out, "/", 1);
}

void html_resolve_url(const char* base, const char* ref, u32 ref_len, Vec<char>* out) {
    // Trim surrounding whitespace (attribute values often carry it).
    while (ref_len && (ref[0] == ' ' || ref[0] == '\n' || ref[0] == '\t' || ref[0] == '\r')) { ++ref; --ref_len; }
    while (ref_len && (ref[ref_len - 1] == ' ' || ref[ref_len - 1] == '\n' || ref[ref_len - 1] == '\t' || ref[ref_len - 1] == '\r')) --ref_len;
    const u32 blen = base ? (u32)strlen(base) : 0;
    const u32 bscheme = scheme_len(base ? base : "", blen);
    if (scheme_len(ref, ref_len) || !bscheme || blen < bscheme + 2 || memcmp(base + bscheme, "//", 2)) {
        buf_append(out, ref, ref_len);
        return;
    }
    // base = scheme "//" authority path [?query] [#fragment]
    u32 auth_end = bscheme + 2;
    while (auth_end < blen && base[auth_end] != '/' && base[auth_end] != '?' && base[auth_end] != '#') ++auth_end;
    u32 path_end = auth_end;
    while (path_end < blen && base[path_end] != '?' && base[path_end] != '#') ++path_end;
    u32 query_end = path_end;
    while (query_end < blen && base[query_end] != '#') ++query_end;

    if (ref_len >= 2 && ref[0] == '/' && ref[1] == '/') {           // network-path reference
        buf_append(out, base, bscheme);
        buf_append(out, ref, ref_len);
        return;
    }
    if (!ref_len) {
        buf_append(out, base, query_end);
        return;
    }
    if (ref[0] == '#') {
        buf_append(out, base, query_end);
        buf_append(out, ref, ref_len);
        return;
    }
    if (ref[0] == '?') {
        buf_append(out, base, path_end);
        buf_append(out, ref, ref_len);
        return;
    }
    buf_append(out, base, auth_end);
    u32 rpath_end = 0;      // the reference's path part, then its query / fragment as they are
    while (rpath_end < ref_len && ref[rpath_end] != '?' && ref[rpath_end] != '#') ++rpath_end;
    Vec<char> merged = {};
    if (ref[0] == '/') {
        buf_append(&merged, ref, rpath_end);
    } else {
        u32 dir_end = path_end;     // base path up to and including its last '/'
        while (dir_end > auth_end && base[dir_end - 1] != '/') --dir_end;
        if (dir_end == auth_end) buf_append(&merged, "/", 1);
        else buf_append(&merged, base + auth_end, dir_end - auth_end);
        buf_append(&merged, ref, rpath_end);
    }
    append_clean_path(out, merged.data ? merged.data : "", merged.count);
    vec_free(&merged);
    buf_append(out, ref + rpath_end, ref_len - rpath_end);
}
