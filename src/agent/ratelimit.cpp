// Per-account table of the last rate-limit values (agent/ratelimit.h): a small fixed array behind an SRW lock.
#include "agent/ratelimit.h"
#include <windows.h>

namespace {
constexpr u32 RL_SLOTS = 64;
struct Slot {
    u32 account;            // 0 = free
    RateLimits r;
};
SRWLOCK s_lock = SRWLOCK_INIT;
Slot s_slots[RL_SLOTS];
}  // namespace

void ratelimit_store(u32 account, const RateLimits* r) {
    if (!account || !r || !r->time_ms) return;
    AcquireSRWLockExclusive(&s_lock);
    Slot* slot = nullptr;
    Slot* oldest = &s_slots[0];
    for (Slot& s : s_slots) {
        if (s.account == account) { slot = &s; break; }
        if (!slot && !s.account) slot = &s;
        if (s.r.time_ms < oldest->r.time_ms) oldest = &s;
    }
    if (!slot) slot = oldest;
    if (slot->account != account) slot->r = {};
    slot->account = account;
    ratelimit_merge(&slot->r, r);
    ReleaseSRWLockExclusive(&s_lock);
}

bool ratelimit_get(u32 account, RateLimits* out) {
    bool found = false;
    AcquireSRWLockShared(&s_lock);
    for (const Slot& s : s_slots)
        if (account && s.account == account) {
            *out = s.r;
            found = true;
            break;
        }
    ReleaseSRWLockShared(&s_lock);
    return found;
}

void ratelimit_forget(u32 account) {
    AcquireSRWLockExclusive(&s_lock);
    for (Slot& s : s_slots)
        if (s.account == account) s = {};
    ReleaseSRWLockExclusive(&s_lock);
}
