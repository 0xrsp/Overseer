#include "core/str.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

u32 utf8_from_wide(char* out, u32 cap, const wchar_t* s) {
    if (!cap) return 0;
    out[0] = 0;
    if (!s || !*s) return 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, nullptr, nullptr);
    if (n > 0) return (u32)n - 1;
    // Too long: convert into a big enough buffer and cut at a code point boundary.
    const int need = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (need <= 0) return 0;
    char* tmp = (char*)malloc((size_t)need);
    if (!tmp) return 0;
    WideCharToMultiByte(CP_UTF8, 0, s, -1, tmp, need, nullptr, nullptr);
    u32 len = cap - 1;
    while (len > 0 && ((u8)tmp[len] & 0xC0) == 0x80) --len;
    memcpy(out, tmp, len);
    out[len] = 0;
    free(tmp);
    return len;
}

u32 wide_from_utf8(wchar_t* out, u32 cap, const char* s) {
    if (!cap) return 0;
    out[0] = 0;
    if (!s || !*s) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (n > 0) return (u32)n - 1;
    const int need = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (need <= 0) return 0;
    wchar_t* tmp = (wchar_t*)malloc((size_t)need * sizeof(wchar_t));
    if (!tmp) return 0;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, tmp, need);
    u32 len = cap - 1;
    if (len > 0 && tmp[len - 1] >= 0xD800 && tmp[len - 1] <= 0xDBFF) --len;    // don't split a surrogate pair
    memcpy(out, tmp, len * sizeof(wchar_t));
    out[len] = 0;
    free(tmp);
    return len;
}

u32 str_copy(char* out, u32 cap, const char* s) {
    if (!cap) return 0;
    u32 n = 0;
    if (s)
        while (s[n] && n + 1 < cap) { out[n] = s[n]; ++n; }
    if (s && s[n])      // truncated: don't end inside a UTF-8 sequence
        while (n > 0 && ((u8)s[n] & 0xC0) == 0x80) --n;
    out[n] = 0;
    return n;
}

u32 str_append(char* out, u32 cap, const char* s) {
    if (!cap) return 0;
    const u32 len = (u32)strnlen(out, cap);
    if (len >= cap) { out[cap - 1] = 0; return cap - 1; }
    return len + str_copy(out + len, cap - len, s);
}

bool str_ieq(const char* a, const char* b) {
    for (;; ++a, ++b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
        if (!x) return true;
    }
}

bool str_starts_with(const char* s, const char* prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

u32 utf8_encode(u32 cp, char* out) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

bool str_expand_env(char* out, u32 cap, const char* s) {
    wchar_t in[2048], exp[2048];
    if (!wide_from_utf8(in, ARRAY_COUNT(in), s) && s && *s) return false;
    const DWORD n = ExpandEnvironmentStringsW(in, exp, ARRAY_COUNT(exp));
    if (n == 0 || n > ARRAY_COUNT(exp)) return false;
    const u32 len = utf8_from_wide(out, cap, exp);
    return len > 0 || !exp[0];
}

static DWORD attrs8(const char* path8) {
    wchar_t w[1024];
    if (!wide_from_utf8(w, ARRAY_COUNT(w), path8)) return INVALID_FILE_ATTRIBUTES;
    return GetFileAttributesW(w);
}

bool path_is_dir(const char* path8) {
    const DWORD a = attrs8(path8);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool path_is_file(const char* path8) {
    const DWORD a = attrs8(path8);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
