// OSC dispatch: window title (0 / 2), current directory (7 file:// URL, ConEmu 9;9). Everything else is ignored
// (8 hyperlinks, 52 clipboard, 4 / 10 / 11 / 104 colors, other ConEmu 9;x).
#include "term/term_internal.h"
#include "zc/str.h"
#include <string.h>

namespace {

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool has_control(const char* s) {
    for (; *s; ++s)
        if ((u8)*s < 0x20 || *s == 0x7F) return true;
    return false;
}

bool is_drive(const char* s) {
    return ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':';
}

void set_cwd(Term* t, const char* path) {
    if (!path[0] || has_control(path)) return;
    str_copy(t->cwd, TERM_CWD_MAX, path);
    t->cwd_changed = true;
}

// file://host/C:/dir%20x  or  file:///C:/dir  →  C:\dir x. Non-drive paths (WSL, msys) are kept as they are.
void osc7(Term* t, const char* url) {
    if (strncmp(url, "file://", 7) != 0) return;
    const char* path = strchr(url + 7, '/');
    if (!path) return;
    char buf[TERM_CWD_MAX];
    u32 n = 0;
    const char* s = path;
    for (; *s && n + 1 < sizeof(buf); ++s) {
        int hi, lo;
        if (*s == '%' && (hi = hex_digit(s[1])) >= 0 && (lo = hex_digit(s[2])) >= 0) {
            buf[n++] = (char)(hi * 16 + lo);
            s += 2;
        } else {
            buf[n++] = *s;
        }
    }
    if (*s) return;                     // doesn't fit: never a truncated path
    buf[n] = 0;
    if (strlen(buf) != n) return;       // %00
    char* p = buf;
    if (p[0] == '/' && is_drive(p + 1)) {
        ++p;
        for (char* q = p; *q; ++q)
            if (*q == '/') *q = '\\';
        size_t len = strlen(p);
        while (len > 3 && p[len - 1] == '\\') p[--len] = 0;     // keep "C:\"
        if (len == 2) {
            p[2] = '\\';
            p[3] = 0;
        }
    }
    set_cwd(t, p);
}

// ConEmu: ESC ] 9 ; 9 ; "C:\path" ST (quotes optional).
void osc9_9(Term* t, const char* s) {
    char buf[TERM_CWD_MAX];
    if (strlen(s) >= sizeof(buf)) return;   // doesn't fit: never a truncated path
    str_copy(buf, sizeof(buf), s);
    char* p = buf;
    size_t len = strlen(p);
    if (len >= 2 && p[0] == '"' && p[len - 1] == '"') {
        p[len - 1] = 0;
        ++p;
    }
    set_cwd(t, p);
}

} // namespace

void vt_osc_dispatch(Term* t) {
    VtParser* p = &t->vt;
    p->osc[p->osc_len < VT_MAX_OSC ? p->osc_len : VT_MAX_OSC - 1] = 0;
    const char* s = p->osc;
    u32 num = 0;
    if (*s < '0' || *s > '9') return;
    while (*s >= '0' && *s <= '9') {
        num = num * 10 + (u32)(*s++ - '0');
        if (num > VT_PARAM_MAX) return;
    }
    if (*s == ';') ++s;
    else if (*s) return;
    switch (num) {
    case 0:
    case 2:
        str_copy(t->title, TERM_TITLE_MAX, s);
        t->title_changed = true;
        break;
    case 7:     // a truncated OSC string never yields a cwd (the title above is display text: truncation is fine)
        if (!p->osc_overflow) osc7(t, s);
        break;
    case 9:
        if (!p->osc_overflow && s[0] == '9' && s[1] == ';') osc9_9(t, s + 2);
        break;
    default: break;
    }
}
