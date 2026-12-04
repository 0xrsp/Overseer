// Terminal tab table and lifecycle: one Term + one Pty per tab (from sane-win-term's app/tabs.cpp).
//
// Locking: the pty reader thread feeds the Term under tab->lock; the UI thread takes it for everything that touches
// the Term. pty_close is NEVER called with the lock held (the reader may be waiting for it inside on_output →
// deadlock). Close order: pty_close, term_free, free.
#include "app/terminal_tabs.h"
#include "app/app.h"
#include "core/str.h"
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct TermTabTable {
    TermTab* order[TERM_TAB_MAX];
    u32 count;
    TermTab* active;
    u32 next_id;
};
}  // namespace

static TermTabTable s_tabs;

u32 term_tabs_count() { return s_tabs.count; }
TermTab* term_tabs_at(u32 index) { return index < s_tabs.count ? s_tabs.order[index] : nullptr; }
TermTab* term_tabs_active() { return s_tabs.active; }

static i32 index_of(const TermTab* t) {
    for (u32 i = 0; i < s_tabs.count; ++i)
        if (s_tabs.order[i] == t) return (i32)i;
    return -1;
}

void term_tabs_activate(TermTab* t) {
    if (t && index_of(t) >= 0) s_tabs.active = t;
}

bool term_tab_is_live(const TermTab* t) {
    const u32 st = t->state.load();
    return t->pty && (st == TTS_STARTING || st == TTS_RUNNING);
}

// ---- pty callbacks (reader / exit threads) -------------------------------------------------------------

// Sends the Term's queued replies (DSR / DA answers) to the pty, outside the lock. Any thread. Replies stay queued
// while the pty isn't assigned yet (the first output can arrive before pty_spawn returns); term_tabs_poll sends them.
static void flush_replies(TermTab* t) {
    u8 buf[512];
    for (;;) {
        AcquireSRWLockExclusive(&t->lock);
        Pty* p = t->pty;
        const u32 n = p ? term_take_reply(&t->term, buf, sizeof(buf)) : 0;
        ReleaseSRWLockExclusive(&t->lock);
        if (!n) return;
        pty_write(p, buf, n);
    }
}

static void on_output(void* user, const u8* data, u32 len) {
    TermTab* t = (TermTab*)user;
    AcquireSRWLockExclusive(&t->lock);
    term_feed(&t->term, data, len);
    ReleaseSRWLockExclusive(&t->lock);
    flush_replies(t);
    app_wake();
}

static void on_exit(void* user, u32 exit_code, const char* error) {
    TermTab* t = (TermTab*)user;
    t->exit_code = exit_code;
    if (error) str_copy(t->error, sizeof(t->error), error);
    t->state.store(error ? TTS_FAILED : TTS_EXITED);
    app_wake();
}

// ---- lifecycle -----------------------------------------------------------------------------------------

static void fail(TermTab* t, const char* error) {
    str_copy(t->error, sizeof(t->error), error && *error ? error : "unknown error");
    t->exit_code = 0xFFFFFFFFu;
    t->state.store(TTS_FAILED);
}

// Fresh Term at the last grid size + the child process. On failure the tab is TTS_FAILED.
static void tab_start(TermTab* t) {
    t->state.store(TTS_STARTING);
    t->shown_state = TTS_STARTING;
    t->exit_code = 0;
    t->error[0] = 0;
    term_view_init(&t->view);
    u32 cols = 0, rows = 0;
    term_view_last_grid(&cols, &rows);
    if (!term_init(&t->term, cols, rows, TERM_SCROLLBACK)) {
        fail(t, "out of memory");
        return;
    }
    PtySpawn spec = {};
    spec.cmdline = t->cmdline;
    spec.cwd = t->cwd[0] ? t->cwd : nullptr;
    spec.env = t->env;
    spec.cols = t->term.cols;
    spec.rows = t->term.rows;
    char err[256] = {};
    Pty* pty = pty_spawn(&spec, on_output, on_exit, t, err, sizeof(err));
    if (!pty) {
        fail(t, err);
        return;
    }
    AcquireSRWLockExclusive(&t->lock);
    t->pty = pty;
    ReleaseSRWLockExclusive(&t->lock);
    u32 starting = TTS_STARTING;      // unless the child already ended
    t->state.compare_exchange_strong(starting, TTS_RUNNING);
}

// Ends the child and frees the Term (the tab itself stays). Never under the lock.
static void tab_stop(TermTab* t) {
    if (t->pty) {
        pty_close(t->pty);      // joins the callbacks
        t->pty = nullptr;
    }
    term_free(&t->term);
    memset(&t->term, 0, sizeof(t->term));
}

static bool fits(const char* s, u32 cap) { return !s || strnlen(s, cap) < cap; }

TermTab* term_tabs_open(const TermTabSpec* spec) {
    if (!spec || !spec->cmdline || !spec->cmdline[0] || s_tabs.count >= TERM_TAB_MAX) return nullptr;
    if (!fits(spec->cmdline, sizeof(TermTab::cmdline)) || !fits(spec->cwd, sizeof(TermTab::cwd)) ||
        !fits(spec->env, sizeof(TermTab::env)))
        return nullptr;
    TermTab* t = (TermTab*)malloc(sizeof(TermTab));
    if (!t) return nullptr;
    new (t) TermTab();          // value-initialized: zeroed fields, atomics constructed
    t->id = ++s_tabs.next_id;
    str_copy(t->title, sizeof(t->title), spec->title ? spec->title : "");
    str_copy(t->program, sizeof(t->program), spec->program ? spec->program : "");
    str_copy(t->cmdline, sizeof(t->cmdline), spec->cmdline);
    str_copy(t->cwd, sizeof(t->cwd), spec->cwd ? spec->cwd : "");
    str_copy(t->env, sizeof(t->env), spec->env ? spec->env : "");
    t->close_on_exit = spec->close_on_exit;
    InitializeSRWLock(&t->lock);
    s_tabs.order[s_tabs.count++] = t;
    s_tabs.active = t;
    tab_start(t);
    app_wake();
    return t;
}

void term_tabs_close(TermTab* t) {
    const i32 idx = index_of(t);
    if (idx < 0) return;
    for (u32 i = (u32)idx; i + 1 < s_tabs.count; ++i) s_tabs.order[i] = s_tabs.order[i + 1];
    --s_tabs.count;
    if (s_tabs.active == t) {
        // The neighbor to the right takes its place, else the one to the left.
        const u32 next = (u32)idx < s_tabs.count ? (u32)idx : s_tabs.count - 1;
        s_tabs.active = s_tabs.count ? s_tabs.order[next] : nullptr;
    }
    tab_stop(t);
    t->~TermTab();
    free(t);
    app_wake();
}

void term_tabs_restart(TermTab* t) {
    if (index_of(t) < 0) return;
    tab_stop(t);
    tab_start(t);
    app_wake();
}

void term_tabs_close_all() {
    while (s_tabs.count) {
        TermTab* t = s_tabs.order[--s_tabs.count];
        tab_stop(t);
        t->~TermTab();
        free(t);
    }
    s_tabs.active = nullptr;
}

// Copies `s` without control characters (OSC titles come from the child process).
static void copy_printable(char* out, u32 cap, const char* s) {
    u32 n = 0;
    for (; *s && n + 1 < cap; ++s)
        if ((u8)*s >= 0x20 && *s != 0x7F) out[n++] = *s;
    if (*s) {   // truncated: don't end inside a UTF-8 sequence
        u32 lead = n;
        while (lead && ((u8)out[lead - 1] & 0xC0) == 0x80) --lead;
        if (lead) {
            const u8 b = (u8)out[lead - 1];
            const u32 need = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
            if (n - (lead - 1) < need) n = lead - 1;
        }
    }
    out[n] = 0;
}

void term_tab_title(TermTab* t, char* out, u32 cap) {
    if (!cap) return;
    if (t->title[0]) {
        copy_printable(out, cap, t->title);
        return;
    }
    char title[TERM_TITLE_MAX] = {};
    AcquireSRWLockShared(&t->lock);
    if (t->term.cols) str_copy(title, sizeof(title), t->term.title);
    ReleaseSRWLockShared(&t->lock);
    copy_printable(out, cap, title);
    if (!out[0]) copy_printable(out, cap, t->program[0] ? t->program : "Terminal");
}

// ---- per-frame -----------------------------------------------------------------------------------------

// Feeds an app message into the tab's Term (UI thread; the reader has finished or never ran).
static void term_note(TermTab* t, const char* text) {
    AcquireSRWLockExclusive(&t->lock);
    if (t->term.cols) term_feed(&t->term, (const u8*)text, strlen(text));
    ReleaseSRWLockExclusive(&t->lock);
}

static void show_exit(TermTab* t) {
    char code[24];
    if (t->exit_code >= 0x80000000u) snprintf(code, sizeof(code), "0x%08X", t->exit_code);
    else snprintf(code, sizeof(code), "%u", t->exit_code);
    char msg[160];
    snprintf(msg, sizeof(msg), "\x1b[0m\r\n\x1b[2m[process exited with code %s \xE2\x80\x94 Enter: restart, Esc: close]\x1b[0m", code);
    term_note(t, msg);
}

static void show_failure(TermTab* t) {
    char err[sizeof(t->error)];
    str_copy(err, sizeof(err), t->error);
    for (char* c = err; *c; ++c)
        if ((u8)*c < 0x20 || *c == 0x7F) *c = ' ';      // never let an error string carry escape sequences
    char msg[sizeof(err) + 160];
    snprintf(msg, sizeof(msg), "\x1b[0m\r\n\x1b[31m[failed to start: %s]\x1b[0m\r\n\x1b[2m[Enter: retry, Esc: close]\x1b[0m", err);
    term_note(t, msg);
}

void term_tabs_poll() {
    for (u32 i = s_tabs.count; i-- > 0;) {
        TermTab* t = s_tabs.order[i];
        const u32 st = t->state.load();
        if (st == TTS_STARTING || st == TTS_RUNNING) {
            if (t->pty) flush_replies(t);
            t->shown_state = st;
            continue;
        }
        if (t->shown_state == st) continue;
        t->shown_state = st;
        if (st == TTS_FAILED) {
            show_failure(t);
        } else {
            if (t->close_on_exit) {
                term_tabs_close(t);
                continue;
            }
            show_exit(t);
        }
        app_wake();
    }
}
