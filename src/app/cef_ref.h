#pragma once
// CEF C API plumbing: ref counting for our handler structs and cef_string_t <-> UTF-8.
//
// A handler is a struct whose FIRST member is the cef_*_t it implements, followed by a CefRefCount:
//     struct LoadHandler { cef_load_handler_t cef; CefRefCount rc; };
//     cef_ref_init(&h, on_zero);           // count = 1 (ours); on_zero(obj) runs when it drops to 0 (may be null)
//
// C API ownership rules (CEF's translator layer):
//   - add_ref a struct before passing it to CEF as a non-self argument, or returning it from a getter;
//   - release every ref-counted struct CEF passes to our callbacks (except self) and every one a CEF function returns.
#include "core/types.h"
#include "include/capi/cef_base_capi.h"
#include <stddef.h>
#include <string.h>
#include <atomic>

struct CefRefCount {
    std::atomic<i32> n;
    void (*on_zero)(void* obj);
};

template <class T> struct CefRefImpl {
    static T* obj(cef_base_ref_counted_t* b) { return (T*)(void*)b; }
    static void CEF_CALLBACK add_ref(cef_base_ref_counted_t* b) { obj(b)->rc.n.fetch_add(1, std::memory_order_relaxed); }
    static int CEF_CALLBACK release(cef_base_ref_counted_t* b) {
        T* t = obj(b);
        if (t->rc.n.fetch_sub(1, std::memory_order_acq_rel) != 1) return 0;
        if (t->rc.on_zero) t->rc.on_zero(t);
        return 1;
    }
    static int CEF_CALLBACK has_one_ref(cef_base_ref_counted_t* b) { return obj(b)->rc.n.load(std::memory_order_acquire) == 1; }
    static int CEF_CALLBACK has_at_least_one_ref(cef_base_ref_counted_t* b) { return obj(b)->rc.n.load(std::memory_order_acquire) >= 1; }
};

// Sets the base (size = the CEF struct's size, ref functions) and the count to 1. Callback members are set by
// the caller afterwards.
template <class T> inline void cef_ref_init(T* t, void (*on_zero)(void*) = nullptr) {
    static_assert(offsetof(T, cef) == 0, "the CEF struct must be the first member");
    memset(&t->cef, 0, sizeof(t->cef));
    cef_base_ref_counted_t* b = (cef_base_ref_counted_t*)(void*)&t->cef;
    b->size = sizeof(t->cef);
    b->add_ref = CefRefImpl<T>::add_ref;
    b->release = CefRefImpl<T>::release;
    b->has_one_ref = CefRefImpl<T>::has_one_ref;
    b->has_at_least_one_ref = CefRefImpl<T>::has_at_least_one_ref;
    t->rc.n.store(1, std::memory_order_relaxed);
    t->rc.on_zero = on_zero;
}

// Any ref-counted CEF struct (its first member is cef_base_ref_counted_t, possibly nested).
inline void cef_add_ref(void* p) {
    if (p) { cef_base_ref_counted_t* b = (cef_base_ref_counted_t*)p; b->add_ref(b); }
}
inline void cef_release(void* p) {
    if (p) { cef_base_ref_counted_t* b = (cef_base_ref_counted_t*)p; b->release(b); }
}
// Returns `p` with one more reference (for getters handing our handlers to CEF).
template <class T> inline T* cef_ref_out(T* p) { cef_add_ref(p); return p; }

// Non-owning cef_string_t over a UTF-16 buffer (valid while the buffer is).
inline cef_string_t cef_str_view(const wchar_t* s, size_t len) {
    cef_string_t r = {};
    r.str = (char16_t*)s;
    r.length = len;
    return r;
}
// UTF-8 -> owned UTF-16 cef_string_t (free with cef_str_free). Empty string on failure.
cef_string_t cef_str_from_utf8(const char* s);
void cef_str_free(cef_string_t* s);
// cef_string_t -> UTF-8 into a bounded buffer (always NUL-terminated; truncated at a code point). Returns the length.
u32 cef_str_to_utf8(const cef_string_t* s, char* out, u32 cap);
// Frees a userfree string returned by CEF after converting it.
u32 cef_userfree_to_utf8(cef_string_userfree_t s, char* out, u32 cap);
