// Link destinations in model output (text/link_target.h).
#include "text/link_target.h"
#include "agent/glob.h"
#include "browser/url_input.h"
#include "core/str.h"
#include "net/url.h"
#include <string.h>

static bool is_alpha(char c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_sep(char c) { return c == '/' || c == '\\'; }

static bool starts_ci(const char* s, u32 n, const char* prefix) {
    const u32 k = (u32)strlen(prefix);
    return n > k && !_strnicmp(s, prefix, k);
}

// "<scheme>:" ahead of anything but a line number ("a.cpp:12" is a file). A drive ("C:") is one letter.
static bool has_scheme(const char* s, u32 n) {
    u32 k = 0;
    while (k < n && (is_alpha(s[k]) || (k && (is_digit(s[k]) || s[k] == '+' || s[k] == '.' || s[k] == '-')))) ++k;
    if (k < 2 || k >= n || s[k] != ':') return false;
    for (u32 i = k + 1; i < n; ++i)
        if (!is_digit(s[i]) && s[i] != ':') return true;
    return k + 1 == n;
}

// "a.cpp:12" / "a.cpp:12:3" -> "a.cpp". Never touches a drive's colon.
static void strip_line_suffix(char* p) {
    for (int pass = 0; pass < 2; ++pass) {
        const u32 n = (u32)strlen(p);
        u32 k = n;
        while (k && is_digit(p[k - 1])) --k;
        if (k == n || k < 3 || p[k - 1] != ':') return;
        p[k - 1] = 0;
    }
}

u8 link_target(const char* url, u32 len, const char* base, char* out, u32 cap) {
    if (out && cap) out[0] = 0;
    if (!url || !len || len >= PATH_CAP || !out || !cap) return LINK_NONE;
    char s[PATH_CAP];
    for (u32 i = 0; i < len; ++i) {
        if ((u8)url[i] < 0x20 || url[i] == 0x7F || url[i] == '"') return LINK_NONE;
        s[i] = url[i];
    }
    s[len] = 0;
    if (starts_ci(s, len, "https://") || starts_ci(s, len, "http://") || starts_ci(s, len, "mailto:")) {
        if (strchr(s, ' ')) return LINK_NONE;
        return str_copy(out, cap, s) == len ? LINK_WEB : LINK_NONE;
    }
    char path[PATH_CAP];
    if (starts_ci(s, len, "file:")) {
        if (!url_file_path(s, path, sizeof(path))) return LINK_NONE;
    } else {
        if (has_scheme(s, len)) return LINK_NONE;
        u32 e = 0;
        while (e < len && s[e] != '#' && s[e] != '?') ++e;
        if (!url_decode(path, sizeof(path), s, e, false)) return LINK_NONE;
        if (path[0] == '/' && is_alpha(path[1]) && path[2] == ':') memmove(path, path + 1, strlen(path));     // "/C:/x"
        strip_line_suffix(path);
    }
    if (is_sep(path[0]) && is_sep(path[1])) return LINK_NONE;      // UNC / device path
    return path_resolve(base, path, out, cap) ? LINK_FILE : LINK_NONE;
}

bool link_is_image(const char* path) {
    if (!path) return false;
    const char* dot = nullptr;
    for (const char* p = path; *p; ++p) {
        if (*p == '.') dot = p;
        else if (is_sep(*p)) dot = nullptr;
    }
    if (!dot) return false;
    static const char* const EXTS[] = { ".png", ".jpg", ".jpeg", ".gif", ".webp" };
    for (const char* e : EXTS)
        if (str_ieq(dot, e)) return true;
    return false;
}
