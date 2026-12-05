// cef_string_t (UTF-16) <-> UTF-8 for the CEF glue (cef_ref.h).
#include "app/cef_ref.h"
#include "zc/str.h"
#include <stdlib.h>
#include "include/internal/cef_string.h"

static void CEF_CALLBACK free_utf16(char16_t* s) { free(s); }

cef_string_t cef_str_from_utf8(const char* s) {
    cef_string_t r = {};
    if (!s || !*s) return r;
    const size_t n = strlen(s);
    if (n > 64u * 1024 * 1024) return r;
    wchar_t* w = (wchar_t*)malloc((n + 1) * sizeof(wchar_t));
    if (!w) return r;
    const u32 len = wide_from_utf8_trunc(w, (u32)(n + 1), s);
    r.str = (char16_t*)w;
    r.length = len;
    r.dtor = free_utf16;
    return r;
}

void cef_str_free(cef_string_t* s) {
    if (s->dtor && s->str) s->dtor(s->str);
    *s = {};
}

u32 cef_str_to_utf8(const cef_string_t* s, char* out, u32 cap) {
    if (!cap) return 0;
    u32 o = 0;
    if (s && s->str) {
        for (size_t i = 0; i < s->length; ++i) {
            u32 cp = s->str[i];
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < s->length && s->str[i + 1] >= 0xDC00 && s->str[i + 1] <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (s->str[i + 1] - 0xDC00);
                ++i;
            } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            char buf[4];
            const u32 n = utf8_encode(cp, buf);
            if (o + n >= cap) break;
            memcpy(out + o, buf, n);
            o += n;
        }
    }
    out[o] = 0;
    return o;
}

u32 cef_userfree_to_utf8(cef_string_userfree_t s, char* out, u32 cap) {
    const u32 n = cef_str_to_utf8(s, out, cap);
    if (s) cef_string_userfree_utf16_free(s);
    else if (cap) out[0] = 0;
    return n;
}
