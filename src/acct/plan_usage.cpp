// Plan usage store (acct/plan_usage.h): last values per account behind one lock.
#include "acct/plan_usage.h"
#include "core/str.h"
#include <windows.h>
#include <string.h>

namespace {

constexpr u32 SLOTS = 64;

struct Slot {
    u32 account;                // 0 = free
    PlanUsage u;
};

struct Store {
    SRWLOCK lock;
    Slot slots[SLOTS];
};
Store g_store = { SRWLOCK_INIT, {} };

void init(PlanUsage* u) {
    memset(u, 0, sizeof(*u));
    u->session_cost_usd = -1.0;
}

// The account's slot (claimed when missing; the least recently changed one goes when full). Lock held.
PlanUsage* claim(u32 account) {
    Slot* free_slot = nullptr;
    Slot* oldest = &g_store.slots[0];
    for (Slot& s : g_store.slots) {
        if (s.account == account) return &s.u;
        if (!s.account && !free_slot) free_slot = &s;
        if (s.u.time_ms < oldest->u.time_ms) oldest = &s;
    }
    Slot* s = free_slot ? free_slot : oldest;
    s->account = account;
    init(&s->u);
    return &s->u;
}

}  // namespace

void plan_usage_note_rate(u32 account, const PlanRateEvent* e, u64 now_ms) {
    if (!account || !e) return;
    AcquireSRWLockExclusive(&g_store.lock);
    plan_apply_rate(claim(account), e, now_ms);
    ReleaseSRWLockExclusive(&g_store.lock);
}

void plan_usage_note_context(u32 account, u64 used, u64 size, f64 cost_usd, u64 now_ms) {
    if (!account) return;
    AcquireSRWLockExclusive(&g_store.lock);
    PlanUsage* u = claim(account);
    u->ctx_used = used;
    if (size) u->ctx_size = size;
    if (cost_usd >= 0.0) u->session_cost_usd = cost_usd;
    u->ctx_ms = u->time_ms = now_ms;
    ReleaseSRWLockExclusive(&g_store.lock);
}

void plan_usage_set_windows(u32 account, const PlanUsage* parsed, u64 now_ms) {
    if (!account || !parsed) return;
    AcquireSRWLockExclusive(&g_store.lock);
    PlanUsage* u = claim(account);
    if (parsed->plan[0]) str_copy(u->plan, sizeof(u->plan), parsed->plan);
    u->win_count = parsed->win_count < PLAN_WIN_MAX ? parsed->win_count : PLAN_WIN_MAX;
    memcpy(u->win, parsed->win, sizeof(PlanWindow) * u->win_count);
    str_copy(u->extra, sizeof(u->extra), parsed->extra);
    u->windows_ms = u->time_ms = now_ms;
    u->unavailable = false;
    u->note[0] = 0;
    ReleaseSRWLockExclusive(&g_store.lock);
}

void plan_usage_set_refreshing(u32 account, bool running, u64 now_ms) {
    if (!account) return;
    AcquireSRWLockExclusive(&g_store.lock);
    PlanUsage* u = claim(account);
    u->refreshing = running;
    if (!running) u->refresh_ms = now_ms;
    u->time_ms = now_ms;
    ReleaseSRWLockExclusive(&g_store.lock);
}

bool plan_usage_begin_refresh(u32 account, u32 min_age_ms, u64 now_ms) {
    if (!account) return false;
    AcquireSRWLockExclusive(&g_store.lock);
    PlanUsage* u = claim(account);
    const bool go = !u->refreshing && (!u->refresh_ms || now_ms < u->refresh_ms || now_ms - u->refresh_ms >= min_age_ms);
    if (go) {
        u->refreshing = true;
        u->time_ms = now_ms;
    }
    ReleaseSRWLockExclusive(&g_store.lock);
    return go;
}

void plan_usage_set_note(u32 account, const char* note, bool unavailable, u64 now_ms) {
    if (!account) return;
    AcquireSRWLockExclusive(&g_store.lock);
    PlanUsage* u = claim(account);
    str_copy(u->note, sizeof(u->note), note ? note : "");
    u->unavailable = unavailable;
    u->time_ms = now_ms;
    ReleaseSRWLockExclusive(&g_store.lock);
}

bool plan_usage_get(u32 account, PlanUsage* out) {
    init(out);
    bool found = false;
    AcquireSRWLockShared(&g_store.lock);
    for (const Slot& s : g_store.slots)
        if (account && s.account == account) {
            *out = s.u;
            found = true;
            break;
        }
    ReleaseSRWLockShared(&g_store.lock);
    return found;
}

void plan_usage_forget(u32 account) {
    AcquireSRWLockExclusive(&g_store.lock);
    for (Slot& s : g_store.slots)
        if (s.account == account) {
            s.account = 0;
            init(&s.u);
        }
    ReleaseSRWLockExclusive(&g_store.lock);
}

void plan_usage_clear() {
    AcquireSRWLockExclusive(&g_store.lock);
    for (Slot& s : g_store.slots) {
        s.account = 0;
        init(&s.u);
    }
    ReleaseSRWLockExclusive(&g_store.lock);
}
