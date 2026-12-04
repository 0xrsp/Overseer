#pragma once
// Child processes behind a ConPTY pseudo console (from sane-win-term, local sessions only: no elevated broker).
//
// Threading: callbacks run on internal threads (never the caller's). For one Pty, on_output calls are serialized
// and in order; on_exit is the last callback and runs exactly once. After pty_close returns, no callback for that
// Pty is running or will run.
#include "core/types.h"

struct Pty;     // opaque

struct PtySpawn {
    const char* cmdline;    // UTF-8 command line (exe + arguments), as for CreateProcessW
    const char* cwd;        // UTF-8 start directory; null / empty = this process's
    const char* env;        // extra environment, UTF-8 "NAME=value\n..." lines merged over the inherited environment;
                            // null / empty = none
    u32 cols, rows;         // initial size (clamped to [1, 1000])
};

// Bytes written by the child (VT output). `data` is only valid during the call.
typedef void (*PtyOutputFn)(void* user, const u8* data, u32 len);
// The child ended (`exit_code`), or the session failed (`error` non-null, UTF-8; exit_code is then 0xFFFFFFFF).
typedef void (*PtyExitFn)(void* user, u32 exit_code, const char* error);

// Starts the child. Fails synchronously: returns null and fills `err` (UTF-8).
Pty* pty_spawn(const PtySpawn* spec, PtyOutputFn on_output, PtyExitFn on_exit, void* user, char* err, u32 err_cap);

// Input to the child (keyboard bytes). Thread-safe; never blocks (queued for a writer thread). Returns false when
// the session has ended or too much input is pending.
bool pty_write(Pty* p, const void* data, u32 len);

// New size in cells. Thread-safe.
void pty_resize(Pty* p, u32 cols, u32 rows);

// Ends the session: terminates the child if it still runs (its process tree via the pseudo console), waits for the
// callbacks to finish, frees everything. Safe to call from any thread except inside this Pty's own callbacks.
// If on_exit hasn't run yet it runs during pty_close (on an internal thread; don't hold a lock it needs).
void pty_close(Pty* p);

// Process id of the child.
u32 pty_pid(const Pty* p);

// Current directory of the child process (PEB read). UTF-8. False when unknown (process gone, ...).
bool pty_query_cwd(const Pty* p, char* out, u32 cap);
