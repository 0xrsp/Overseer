// Pull request CI watch, the table and the polls (agent/prwatch.h): one thread-pool timer per session runs
// `gh pr view` for the watches that are due, one at a time, and re-arms itself for the next one.
#include "agent/prwatch.h"
#include "zc/json.h"
#include "zc/proc.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr u64 FIRST_POLL_MS = 5000;         // after the PR is created / the agent pushed: CI registers its checks
constexpr u32 GH_TIMEOUT_MS = 30000;
constexpr u64 GH_OUT_MAX = 4u << 20;

char s_gh[PATH_CAP];                        // test hooks (prwatch_set_gh): "" = gh.exe
u64 s_first_poll_ms = FIRST_POLL_MS;

void lock(PrWatches* ws) { AcquireSRWLockExclusive((SRWLOCK*)&ws->lock); }
void unlock(PrWatches* ws) { ReleaseSRWLockExclusive((SRWLOCK*)&ws->lock); }

bool active(const PrWatch* w) { return w->id && !pr_phase_ended(w->phase); }

// Arms the timer for the earliest due watch (none: stays off). Lock held.
void arm(PrWatches* ws) {
    if (!ws->timer || ws->stopping || ws->polling) return;
    u64 next = 0;
    for (const PrWatch& w : ws->w)
        if (active(&w) && w.next_ms && (!next || w.next_ms < next)) next = w.next_ms;
    if (!next) {
        SetThreadpoolTimer((PTP_TIMER)ws->timer, nullptr, 0, 0);
        return;
    }
    const u64 now = tr_now_ms();
    const u64 wait_ms = next > now ? next - now : 0;
    LARGE_INTEGER li;
    li.QuadPart = -(LONGLONG)(wait_ms * 10000);     // relative, 100 ns units
    FILETIME ft;
    ft.dwLowDateTime = li.LowPart;
    ft.dwHighDateTime = (DWORD)li.HighPart;
    SetThreadpoolTimer((PTP_TIMER)ws->timer, &ft, 0, 1000);
}

// First line of gh's error output (or why it didn't run), for the UI.
void gh_error(const ProcResult* r, char* out, u32 cap) {
    const char* src = r->error[0] ? r->error : r->err.data && r->err.count ? r->err.data : "gh failed";
    if (r->timed_out) src = "gh timed out";
    else if (!r->started) src = "the GitHub CLI (gh) isn't installed or couldn't start";
    u32 n = 0;
    while (src[n] && src[n] != '\n' && src[n] != '\r' && n + 1 < cap) ++n;
    str_copy_n(out, cap, src, n);
}

// Runs gh for one pull request: `target` = its URL, or its number with `dir` the folder whose git remote names the
// repository. True with *poll filled; else err says why.
bool gh_view(PrWatches* ws, const char* target, const char* dir, PrPoll* poll, char* err, u32 cap) {
    const char* args[] = { "pr", "view", target, "--json", "url,state,headRefOid,statusCheckRollup" };
    static const char* const ENV[] = { "GH_PROMPT_DISABLED=1", "GH_NO_UPDATE_NOTIFIER=1", "GH_SPINNER_DISABLED=1",
                                       "NO_COLOR=1", "CLICOLOR=0" };
    ProcOpts o = {};
    o.exe = s_gh[0] ? s_gh : "gh.exe";
    o.search = PROC_SEARCH_SYSTEM;
    o.args = args;
    o.arg_count = ARRAY_COUNT(args);
    o.env = ENV;
    o.env_count = ARRAY_COUNT(ENV);
    o.flags = PROC_STDERR_SEPARATE;
    o.cwd = dir && dir[0] ? dir : nullptr;
    o.timeout_ms = GH_TIMEOUT_MS;
    o.max_stdout = GH_OUT_MAX;
    o.stderr_keep = 4096;
    o.cancel = &ws->cancel;
    ProcResult r = {};
    const bool ran = proc_run(&o, &r);
    bool ok = false;
    if (ran) {
        ok = prwatch_parse_view(r.out.data, r.out.count, poll);
        if (!ok) str_copy(err, cap, "gh gave an answer that isn't the expected JSON");
    } else {
        gh_error(&r, err, cap);
    }
    proc_result_free(&r);
    return ok;
}

void CALLBACK on_timer(PTP_CALLBACK_INSTANCE, void* ctx, PTP_TIMER) {
    PrWatches* ws = (PrWatches*)ctx;
    lock(ws);
    if (ws->polling || ws->stopping) {
        unlock(ws);
        return;
    }
    ws->polling = true;
    for (;;) {
        const u64 now = tr_now_ms();
        u32 id = 0;
        char target[sizeof(PrRef::url)], dir[sizeof(PrWatch::dir)] = "";
        for (const PrWatch& w : ws->w)
            if (active(&w) && w.next_ms && w.next_ms <= now + 500) {
                id = w.id;
                if (w.ref.owner[0]) {
                    str_copy(target, sizeof(target), w.ref.url);
                } else {
                    snprintf(target, sizeof(target), "%u", w.ref.number);
                    str_copy(dir, sizeof(dir), w.dir);
                }
                break;
            }
        if (!id || ws->stopping) break;
        unlock(ws);
        PrPoll poll;
        char err[200] = "";
        const bool ok = gh_view(ws, target, dir, &poll, err, sizeof(err));
        lock(ws);
        u8 step = PRSTEP_CHANGED;
        bool found = false;
        for (PrWatch& w : ws->w)
            if (w.id == id) {
                if (ws->stopping) break;
                const bool resolving = !w.ref.owner[0];
                step = prwatch_step(&w, ok ? &poll : nullptr, err, tr_now_ms());
                found = true;
                // Named by number and watched already under its URL: the older watch stays.
                for (const PrWatch& o : ws->w)
                    if (resolving && w.ref.owner[0] && o.id && o.id != w.id && !strcmp(o.ref.url, w.ref.url)) {
                        w = {};
                        step = PRSTEP_CHANGED;
                        break;
                    }
            }
        if (!found) continue;
        ++ws->gen;
        void (*fn)(void*, u8) = ws->on_event;
        void* user = ws->user;
        unlock(ws);
        if (fn) fn(user, step == PRSTEP_REPORT ? (u8)PRE_REPORT : (u8)PRE_CHANGED);
        lock(ws);
    }
    ws->polling = false;
    arm(ws);
    unlock(ws);
}

}  // namespace

void prwatch_set_gh(const char* exe, u32 first_poll_ms) {
    str_copy(s_gh, sizeof(s_gh), exe ? exe : "");
    s_first_poll_ms = first_poll_ms ? first_poll_ms : FIRST_POLL_MS;
}

bool prwatch_add(PrWatches* ws, const PrRef* ref, const char* dir, bool by_user) {
    lock(ws);
    PrWatch* slot = nullptr;
    bool ok = !ws->stopping && ref->number && (ref->owner[0] || (dir && dir[0]));
    for (PrWatch& w : ws->w)
        if (w.id && (ref->owner[0] ? !strcmp(w.ref.url, ref->url) : !w.ref.owner[0] && w.ref.number == ref->number))
            ok = false;
    // A free slot, else the oldest ended watch.
    for (PrWatch& w : ws->w)
        if (!w.id && !slot) slot = &w;
    for (PrWatch& w : ws->w)
        if (!slot && w.id && !active(&w) && !w.report_due) slot = &w;
    if (ok && slot && !ws->timer) ws->timer = CreateThreadpoolTimer(on_timer, ws, nullptr);
    ok = ok && slot && ws->timer;
    if (ok) {
        *slot = {};
        slot->id = ++ws->next_id;
        slot->ref = *ref;
        slot->by_user = by_user;
        if (!ref->owner[0]) str_copy(slot->dir, sizeof(slot->dir), dir);
        slot->added_ms = tr_now_ms();
        slot->next_ms = slot->added_ms + s_first_poll_ms;
        ++ws->gen;
        arm(ws);
    }
    void (*fn)(void*, u8) = ws->on_event;
    void* user = ws->user;
    unlock(ws);
    if (ok && fn) fn(user, PRE_CHANGED);
    return ok;
}

u32 prwatch_take_report(PrWatches* ws, Vec<char>* out) {
    lock(ws);
    u32 n = 0;
    for (PrWatch& w : ws->w) {
        if (!w.id || !w.report_due) continue;
        if (n++) buf_append(out, "\n", 1);
        prwatch_report(&w, out);
    }
    if (n) ++ws->gen;
    unlock(ws);
    return n;
}

u32 prwatch_list(PrWatches* ws, PrWatch* out, u32 cap, u32* gen) {
    lock(ws);
    u32 n = 0;
    for (const PrWatch& w : ws->w)
        if (w.id && n < cap) out[n++] = w;
    if (gen) *gen = ws->gen;
    unlock(ws);
    // oldest first (ids grow)
    for (u32 i = 1; i < n; ++i)
        for (u32 j = i; j > 0 && out[j - 1].id > out[j].id; --j) {
            const PrWatch t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    return n;
}

bool prwatch_set_fix(PrWatches* ws, u32 id, u8 fix) {
    lock(ws);
    bool ok = false;
    for (PrWatch& w : ws->w)
        if (id && w.id == id) {
            w.fix = fix <= PRFIX_AUTO ? fix : (u8)PRFIX_ASK;
            if (fix == PRFIX_AUTO) w.auto_rounds = 0;
            ok = true;
        }
    if (ok) ++ws->gen;
    unlock(ws);
    return ok;
}

void prwatch_resume(PrWatches* ws) {
    lock(ws);
    const u64 soon = tr_now_ms() + s_first_poll_ms;
    bool any = false;
    for (PrWatch& w : ws->w)
        if (active(&w) && (!w.next_ms || w.next_ms > soon)) {
            w.next_ms = soon;
            any = true;
        }
    if (any) arm(ws);
    unlock(ws);
}

bool prwatch_remove(PrWatches* ws, u32 id) {
    lock(ws);
    bool ok = false;
    for (PrWatch& w : ws->w)
        if (id && w.id == id) {
            w = {};
            ok = true;
        }
    if (ok) {
        ++ws->gen;
        arm(ws);
    }
    unlock(ws);
    return ok;
}

void prwatch_free(PrWatches* ws) {
    lock(ws);
    ws->stopping = true;
    PTP_TIMER t = (PTP_TIMER)ws->timer;
    unlock(ws);
    ws->cancel = true;
    if (t) {
        SetThreadpoolTimer(t, nullptr, 0, 0);
        WaitForThreadpoolTimerCallbacks(t, TRUE);
        CloseThreadpoolTimer(t);
    }
    lock(ws);
    ws->timer = nullptr;
    for (PrWatch& w : ws->w) w = {};
    unlock(ws);
}
