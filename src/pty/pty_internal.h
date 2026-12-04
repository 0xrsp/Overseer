#pragma once
// Internals shared by the src/pty files (not part of the public contract).
#include "core/types.h"
#include "core/vec.h"
#include "pty/pty.h"
#include <windows.h>
#include <atomic>

constexpr u32 PTY_MAX_SIZE = 1000;
inline u32 pty_clamp_size(u32 v) { return v < 1 ? 1 : (v > PTY_MAX_SIZE ? PTY_MAX_SIZE : v); }

// Pending input kept per session before it reaches the child; more is dropped (pty_write returns false).
constexpr u32 PTY_MAX_QUEUED_INPUT = 32u << 20;

// ---- pty_env.cpp ------------------------------------------------------------------------------------------------
// Builds a CREATE_UNICODE_ENVIRONMENT block: `base` (a block as returned by GetEnvironmentStringsW) with the UTF-8
// "NAME=value\n" lines of `extras` merged over it (names compared case-insensitively), sorted by name.
bool pty_env_block(const wchar_t* base, const char* extras, Vec<wchar_t>* out);

// ---- pty_cwd.cpp ------------------------------------------------------------------------------------------------
// Current directory of a 64-bit process from its PEB (handle needs PROCESS_QUERY_LIMITED_INFORMATION | VM_READ).
bool pty_process_cwd(HANDLE process, char* out, u32 cap);

// ---- pty_util.cpp -----------------------------------------------------------------------------------------------
// "<prefix>: <system message for code>" (UTF-8, no trailing newline / period).
void pty_error_text(const char* prefix, u32 code, char* out, u32 cap);
// Waits for a thread; after `grace_ms`, sets *stop (if given) and keeps cancelling its synchronous I/O until it ends.
void pty_join_thread(HANDLE thread, u32 grace_ms, std::atomic<bool>* stop);
// CreateThread with a small stack reservation; null on failure.
HANDLE pty_start_thread(LPTHREAD_START_ROUTINE fn, void* arg, bool suspended);
