#pragma once
// Growable POD array. Plain struct + free functions; memory comes from realloc and is released with vec_free.
#include "core/types.h"
#include <stdlib.h>
#include <string.h>

template <class T> struct Vec {
    T* data;
    u32 count;
    u32 cap;
};

template <class T> inline bool vec_reserve(Vec<T>* v, u32 cap) {
    if (cap <= v->cap) return true;
    u64 n = v->cap ? v->cap : 64;
    while (n < cap) n *= 2;
    if (n > 0xFFFFFFFFu) n = 0xFFFFFFFFu;
    if constexpr (sizeof(T) > 1) {
        if ((size_t)n > ~(size_t)0 / sizeof(T)) return false;
    }
    T* p = (T*)realloc(v->data, (size_t)n * sizeof(T));
    if (!p) return false;
    v->data = p;
    v->cap = (u32)n;
    return true;
}

// Appends one zeroed element; returns null when out of memory (the vector keeps its old contents).
template <class T> inline T* vec_push(Vec<T>* v) {
    if (v->count == 0xFFFFFFFFu) return nullptr;
    if (v->count == v->cap && !vec_reserve(v, v->count + 1)) return nullptr;
    T* p = &v->data[v->count++];
    memset(p, 0, sizeof(T));
    return p;
}

template <class T> inline bool vec_push(Vec<T>* v, const T& x) {
    if (v->count == v->cap) {
        if (v->count == 0xFFFFFFFFu) return false;
        const T copy = x;
        if (!vec_reserve(v, v->count + 1)) return false;
        v->data[v->count++] = copy;
        return true;
    }
    v->data[v->count++] = x;
    return true;
}

// Appends n elements copied from src.
template <class T> inline bool vec_append(Vec<T>* v, const T* src, u32 n) {
    if (n > 0xFFFFFFFFu - v->count) return false;
    if (!vec_reserve(v, v->count + n)) return false;
    memcpy(v->data + v->count, src, (size_t)n * sizeof(T));
    v->count += n;
    return true;
}

template <class T> inline void vec_free(Vec<T>* v) {
    free(v->data);
    *v = {};
}
