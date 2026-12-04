#include "core/strpool.h"
#include <stdlib.h>
#include <string.h>

void strpool_free(StrPool* p) {
    free(p->data);
    *p = {};
}

u32 strpool_add(StrPool* p, const char* s, u32 len) {
    if (!s) return 0;
    if (len == 0xFFFFFFFFu) {
        const size_t n = strlen(s);
        if (n >= 0xFFFFFFF0u) return 0;
        len = (u32)n;
    }
    if (len == 0) return 0;
    const u64 need = (u64)(p->size ? p->size : 1) + len + 1;
    if (need > 0xFFFFFFF0u) return 0;
    if (need > p->cap) {
        u64 cap = p->cap ? p->cap : 4096;
        while (cap < need) cap *= 2;
        if (cap > 0xFFFFFFF0u) cap = 0xFFFFFFF0u;
        char* d = (char*)realloc(p->data, (size_t)cap);
        if (!d) return 0;
        p->data = d;
        p->cap = (u32)cap;
    }
    if (p->size == 0) {
        p->data[0] = 0;
        p->size = 1;
    }
    const u32 off = p->size;
    memcpy(p->data + off, s, len);
    p->data[off + len] = 0;
    p->size += len + 1;
    return off;
}
