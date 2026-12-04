#pragma once
// Terminal tabs: one Term + one Pty each (from sane-win-term's app/tabs). Internal to the terminal panel files.
//
// Threading: the pty reader thread takes `lock` exclusively to feed `term`; the UI thread takes it to draw, resize
// and select. `state`, `exit_code`, `error` are written by the pty exit callback (exit_code / error before state).
// A TermTab is heap-allocated and stays valid until term_tabs_close (which calls pty_close first, never under lock).
#include "app/term_view.h"
#include "pty/pty.h"
#include "term/term.h"
#include <atomic>
#include <windows.h>

constexpr u32 TERM_TAB_MAX = 32;
constexpr u32 TERM_SCROLLBACK = 10000;

enum TermTabState : u32 { TTS_STARTING, TTS_RUNNING, TTS_EXITED, TTS_FAILED };

struct TermTab {
    u32 id;                             // unique per run (ImGui ids)
    char title[128];                    // given title; "" = the shell's title, else `program`
    char program[64];                   // fallback title ("Git Bash", "claude", ...)
    char cmdline[4096];
    char cwd[1024];
    char env[4096];                     // "NAME=value\n" lines
    bool close_on_exit;

    SRWLOCK lock;                       // guards term
    Term term;
    Pty* pty;

    std::atomic<u32> state;             // TermTabState
    u32 exit_code;
    char error[256];                    // UTF-8, TTS_FAILED

    TermView view;                      // UI thread only (term_view.h)
    u32 shown_state;                    // last state term_tabs_poll acted on
};

struct TermTabSpec {
    const char* title;
    const char* program;
    const char* cmdline;
    const char* cwd;
    const char* env;                    // "NAME=value\n" lines
    bool close_on_exit;
};

u32 term_tabs_count();
TermTab* term_tabs_at(u32 index);
TermTab* term_tabs_active();            // null when there are no tabs
void term_tabs_activate(TermTab* t);
// Opens and activates a tab; a spawn failure leaves it in TTS_FAILED showing the error. Null when full / too long.
TermTab* term_tabs_open(const TermTabSpec* spec);
void term_tabs_close(TermTab* t);
void term_tabs_restart(TermTab* t);     // same command, fresh Term
void term_tabs_close_all();
// The child can take input (has a pty and hasn't exited / failed).
bool term_tab_is_live(const TermTab* t);
// Title shown on the tab: given title, else the shell's title (OSC, control characters dropped), else `program`.
void term_tab_title(TermTab* t, char* out, u32 cap);
// UI thread, once per frame: exit / failure notes, close-on-exit, replies queued before the pty was assigned.
void term_tabs_poll();
