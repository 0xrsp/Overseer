// Small Win32 helpers for the pty files: error text, thread start / join.
#include "pty/pty_internal.h"
#include "zc/str.h"
#include <stdio.h>

void pty_error_text(const char* prefix, u32 code, char* out, u32 cap) {
    wchar_t msg[512];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, msg,
                             ARRAY_COUNT(msg), nullptr);
    while (n > 0 && (msg[n - 1] == L'\r' || msg[n - 1] == L'\n' || msg[n - 1] == L' ' || msg[n - 1] == L'.')) --n;
    msg[n] = 0;
    char text[1024];
    if (n) utf8_from_wide_trunc(text, sizeof(text), msg);
    else snprintf(text, sizeof(text), "error %lu", (unsigned long)code);
    out[0] = 0;
    if (prefix && *prefix) {
        str_copy(out, cap, prefix);
        str_append(out, cap, ": ");
    }
    str_append(out, cap, text);
}

void pty_join_thread(HANDLE thread, u32 grace_ms, std::atomic<bool>* stop) {
    if (!thread) return;
    if (WaitForSingleObject(thread, grace_ms) == WAIT_OBJECT_0) return;
    if (stop) *stop = true;
    do CancelSynchronousIo(thread);
    while (WaitForSingleObject(thread, 100) == WAIT_TIMEOUT);
}

HANDLE pty_start_thread(LPTHREAD_START_ROUTINE fn, void* arg, bool suspended) {
    const DWORD flags = STACK_SIZE_PARAM_IS_A_RESERVATION | (suspended ? CREATE_SUSPENDED : 0);
    return CreateThread(nullptr, 256 * 1024, fn, arg, flags, nullptr);
}
