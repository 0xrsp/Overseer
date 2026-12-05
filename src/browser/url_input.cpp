// Address-bar input normalization (url_input.h).
#include "browser/url_input.h"
#include <string.h>

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static bool starts_ci(const char* s, u32 n, const char* p) {
    const u32 pn = (u32)strlen(p);
    if (n < pn) return false;
    for (u32 i = 0; i < pn; ++i)
        if (lower(s[i]) != p[i]) return false;
    return true;
}

namespace {
struct Out {
    char* p;
    u32 cap, n;
    bool ok;
};
}  // namespace

static void put(Out* o, const char* s, u32 n) {
    for (u32 i = 0; i < n; ++i) {
        const char c = s[i];
        const bool space = c == ' ';
        const u32 need = space ? 3 : 1;
        if (o->n + need >= o->cap) { o->ok = false; return; }
        if (space) { memcpy(o->p + o->n, "%20", 3); o->n += 3; }
        else o->p[o->n++] = c;
    }
}
static void puts_(Out* o, const char* s) { put(o, s, (u32)strlen(s)); }

static bool has_scheme_slashes(const char* s, u32 n) {
    // [a-zA-Z][a-zA-Z0-9+.-]*://
    if (!n || !((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z'))) return false;
    for (u32 i = 1; i + 2 < n; ++i) {
        const char c = s[i];
        if (c == ':' ) return s[i + 1] == '/' && s[i + 2] == '/';
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '.' || c == '-'))
            return false;
    }
    return false;
}

static bool is_local_host(const char* s, u32 n) {
    const char* hosts[] = { "localhost", "127.", "[::1]", "0.0.0.0" };
    for (const char* h : hosts) {
        if (!starts_ci(s, n, h)) continue;
        const u32 hn = (u32)strlen(h);
        if (h[hn - 1] == '.') return true;
        if (n == hn || s[hn] == ':' || s[hn] == '/' || s[hn] == '?' || s[hn] == '#') return true;
    }
    return false;
}

bool url_normalize_input(const char* in, char* out, u32 cap) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!in) in = "";
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') ++in;
    u32 n = (u32)strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '\t' || in[n - 1] == '\r' || in[n - 1] == '\n')) --n;
    Out o = { out, cap, 0, true };
    if (!n) {
        puts_(&o, "about:blank");
    } else if (starts_ci(in, n, "javascript:")) {
        return false;
    } else if (has_scheme_slashes(in, n) || starts_ci(in, n, "about:") || starts_ci(in, n, "data:") ||
               starts_ci(in, n, "view-source:") || starts_ci(in, n, "chrome:") || starts_ci(in, n, "devtools:")) {
        put(&o, in, n);
    } else if (n >= 3 && ((in[0] >= 'a' && in[0] <= 'z') || (in[0] >= 'A' && in[0] <= 'Z')) && in[1] == ':' &&
               (in[2] == '\\' || in[2] == '/')) {
        puts_(&o, "file:///");
        for (u32 i = 0; i < n && o.ok; ++i) put(&o, in[i] == '\\' ? "/" : in + i, 1);
    } else if (n >= 3 && in[0] == '\\' && in[1] == '\\') {
        puts_(&o, "file://");
        for (u32 i = 2; i < n && o.ok; ++i) put(&o, in[i] == '\\' ? "/" : in + i, 1);
    } else {
        puts_(&o, is_local_host(in, n) ? "http://" : "https://");
        put(&o, in, n);
    }
    if (!o.ok) {
        out[0] = 0;
        return false;
    }
    out[o.n] = 0;
    return true;
}

bool url_origin(const char* url, char* out, u32 cap) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!url) return false;
    const char* schemes[] = { "https://", "http://", "wss://", "ws://" };
    u32 sn = 0;
    for (const char* sc : schemes)
        if (starts_ci(url, (u32)strlen(url), sc)) { sn = (u32)strlen(sc); break; }
    if (!sn) return false;
    u32 e = sn;
    while (url[e] && url[e] != '/' && url[e] != '?' && url[e] != '#') ++e;
    if (e == sn || e + 1 > cap) return false;
    for (u32 i = 0; i < e; ++i) out[i] = i < sn ? lower(url[i]) : url[i];
    out[e] = 0;
    return true;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool is_slash(char c) { return c == '/' || c == '\\'; }

bool url_file_path(const char* url, char* out, u32 cap) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!url) return false;
    const u32 n = (u32)strlen(url);
    if (!starts_ci(url, n, "file:")) return false;
    u32 i = 5, slashes = 0;
    while (i < n && is_slash(url[i])) { ++i; ++slashes; }
    u32 end = i;
    while (end < n && url[end] != '?' && url[end] != '#') ++end;
    // "file://host/..." names a host; "localhost" is this machine.
    u32 host = i, host_end = i;
    if (slashes == 2) {
        while (host_end < end && !is_slash(url[host_end])) ++host_end;
        if (host_end - host == 9 && starts_ci(url + host, 9, "localhost")) host = host_end;
        i = host_end;
        while (i < end && is_slash(url[i])) ++i;
    }
    u32 o = 0;
    auto put_c = [&](char c) {
        if (o + 1 >= cap) return false;
        out[o++] = c == '/' ? '\\' : c;
        return true;
    };
    if (host < host_end) {          // UNC: \\host\rest
        if (!put_c('\\') || !put_c('\\')) return false;
        for (u32 k = host; k < host_end; ++k)
            if (!put_c(url[k])) return false;
        if (!put_c('\\')) return false;
    } else {                        // drive: "C:" / "C|", then a slash or the end
        if (end - i < 2 || !((url[i] >= 'a' && url[i] <= 'z') || (url[i] >= 'A' && url[i] <= 'Z')) ||
            (url[i + 1] != ':' && url[i + 1] != '|') || (end - i > 2 && !is_slash(url[i + 2])))
            return false;
        if (!put_c(url[i]) || !put_c(':') || !put_c('\\')) return false;
        i += 2;
        while (i < end && is_slash(url[i])) ++i;
    }
    for (; i < end; ++i) {
        char c = url[i];
        if (c == '%' && i + 2 < end && hex_val(url[i + 1]) >= 0 && hex_val(url[i + 2]) >= 0) {
            c = (char)(hex_val(url[i + 1]) * 16 + hex_val(url[i + 2]));
            i += 2;
        }
        if ((u8)c < 0x20 || (u8)c == 0x7F || !put_c(c)) return false;
    }
    out[o] = 0;
    return true;
}
