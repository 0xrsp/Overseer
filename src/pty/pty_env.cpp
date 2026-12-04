// Environment block for a child: inherited environment + profile extras, sorted as CreateProcessW expects.
#include "pty/pty_internal.h"
#include <stdlib.h>
#include <string.h>

namespace {
struct EnvEntry {
    const wchar_t* s;   // "NAME=value"
    u32 len;            // without NUL
    u32 name_len;
};
}  // namespace

constexpr u32 MAX_EXTRAS_BYTES = 65536;

// The name ends at the first '=' after position 0 (hidden per-drive entries look like "=C:=C:\dir").
static u32 name_length(const wchar_t* s, u32 len) {
    for (u32 i = 1; i < len; ++i)
        if (s[i] == L'=') return i;
    return len;
}

static int compare_names(const EnvEntry& a, const EnvEntry& b) {
    return CompareStringOrdinal(a.s, (int)a.name_len, b.s, (int)b.name_len, TRUE) - CSTR_EQUAL;
}

static void add_or_replace(Vec<EnvEntry>* list, const EnvEntry& e, bool* ok) {
    for (u32 i = 0; i < list->count; ++i)
        if (compare_names(list->data[i], e) == 0) {
            list->data[i] = e;
            return;
        }
    if (!vec_push(list, e)) *ok = false;
}

bool pty_env_block(const wchar_t* base, const char* extras, Vec<wchar_t>* out) {
    out->count = 0;
    Vec<EnvEntry> list = {};
    bool ok = true;
    for (const wchar_t* s = base; s && *s;) {
        const u32 len = (u32)wcslen(s);
        add_or_replace(&list, EnvEntry{ s, len, name_length(s, len) }, &ok);
        s += len + 1;
    }

    // Extras: widen all of it once, then cut it into lines in place (the entries point into this buffer).
    wchar_t* wide = nullptr;
    const u32 extras_len = extras ? (u32)strnlen(extras, MAX_EXTRAS_BYTES + 1) : 0;
    if (extras_len > MAX_EXTRAS_BYTES) ok = false;
    else if (extras_len) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, extras, (int)extras_len, nullptr, 0);
        wide = n > 0 ? (wchar_t*)malloc(((size_t)n + 1) * sizeof(wchar_t)) : nullptr;
        if (!wide) ok = false;
        else {
            MultiByteToWideChar(CP_UTF8, 0, extras, (int)extras_len, wide, n);
            wide[n] = 0;
            for (wchar_t* line = wide; *line;) {
                wchar_t* end = line;
                while (*end && *end != L'\n') ++end;
                wchar_t* next = *end ? end + 1 : end;
                *end = 0;
                u32 len = (u32)(end - line);
                if (len && line[len - 1] == L'\r') line[--len] = 0;
                wchar_t* eq = wcschr(line, L'=');
                if (eq && eq != line) add_or_replace(&list, EnvEntry{ line, len, (u32)(eq - line) }, &ok);
                line = next;
            }
        }
    }

    // Insertion sort (an environment has a few hundred entries at most).
    for (u32 i = 1; i < list.count; ++i) {
        const EnvEntry e = list.data[i];
        u32 j = i;
        while (j > 0 && compare_names(list.data[j - 1], e) > 0) {
            list.data[j] = list.data[j - 1];
            --j;
        }
        list.data[j] = e;
    }

    for (u32 i = 0; ok && i < list.count; ++i) {
        const wchar_t nul = 0;
        ok = vec_append(out, list.data[i].s, list.data[i].len) && vec_push(out, nul);
    }
    const wchar_t nul = 0;
    if (ok && list.count == 0) ok = vec_push(out, nul);
    if (ok) ok = vec_push(out, nul);
    vec_free(&list);
    free(wide);
    return ok;
}
