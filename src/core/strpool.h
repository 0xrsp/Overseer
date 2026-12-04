#pragma once
// String pool: one growable buffer of NUL-terminated UTF-8 strings; entities store the u32 offset. Offset 0 is
// always the empty string. Strings are never freed individually, so an offset stays valid for the pool's lifetime
// (the buffer may move: never keep the char* across an add).
#include "core/types.h"

struct StrPool {
    char* data;
    u32 size;           // bytes used (data[0] == 0 once anything was added)
    u32 cap;
};

void strpool_free(StrPool* p);
// Appends a copy of s[0..len) (len = ~0u: strlen) + NUL. Returns its offset; 0 for an empty string or out of memory.
u32 strpool_add(StrPool* p, const char* s, u32 len = 0xFFFFFFFFu);
inline const char* strpool_get(const StrPool* p, u32 off) { return off && off < p->size ? p->data + off : ""; }
