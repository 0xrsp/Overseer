// UI-thread marshaling for agent workers (browser_run_on_ui / browser_post_to_ui): a bounded queue drained by the
// frame hook and the pump timer (so it also runs while the window is minimized).
#include "app/cef_internal.h"
#include "app/app.h"
#include <windows.h>

namespace {
enum : u32 { CALL_PENDING, CALL_RUNNING, CALL_DONE, CALL_CANCELLED };
struct SyncState {
    std::atomic<u32> state;
    std::atomic<i32> refs;
    HANDLE done;
};
struct UiCall {
    void (*fn)(void*);
    void* user;
    SyncState* sync;        // null: fire and forget
};
constexpr u32 QUEUE_CAP = 256;
}  // namespace

static SRWLOCK s_lock = SRWLOCK_INIT;
static UiCall s_queue[QUEUE_CAP];
static u32 s_head, s_count;
static bool s_closed;

static void sync_release(SyncState* s) {
    if (s->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        CloseHandle(s->done);
        free(s);
    }
}

static bool push(const UiCall& c) {
    AcquireSRWLockExclusive(&s_lock);
    const bool ok = !s_closed && s_count < QUEUE_CAP;
    if (ok) s_queue[(s_head + s_count++) % QUEUE_CAP] = c;
    ReleaseSRWLockExclusive(&s_lock);
    if (ok) app_wake();
    return ok;
}

static bool pop(UiCall* c) {
    AcquireSRWLockExclusive(&s_lock);
    const bool ok = s_count > 0;
    if (ok) {
        *c = s_queue[s_head];
        s_head = (s_head + 1) % QUEUE_CAP;
        --s_count;
    }
    ReleaseSRWLockExclusive(&s_lock);
    return ok;
}

static void run_call(const UiCall& c, bool execute) {
    if (!c.sync) {
        if (execute) c.fn(c.user);
        return;
    }
    u32 expect = CALL_PENDING;
    if (c.sync->state.compare_exchange_strong(expect, CALL_RUNNING)) {
        if (execute) c.fn(c.user);
        c.sync->state.store(CALL_DONE, std::memory_order_release);
        SetEvent(c.sync->done);
    }
    sync_release(c.sync);
}

void cef_marshal_run() {
    // Bounded per call so a flood can't starve the frame; the rest runs on the next wake.
    UiCall c;
    for (u32 i = 0; i < QUEUE_CAP && pop(&c); ++i) run_call(c, true);
    AcquireSRWLockShared(&s_lock);
    const bool more = s_count > 0;
    ReleaseSRWLockShared(&s_lock);
    if (more) app_wake();
}

void cef_marshal_shutdown() {
    AcquireSRWLockExclusive(&s_lock);
    s_closed = true;
    ReleaseSRWLockExclusive(&s_lock);
    // Fire-and-forget calls still run (they may own memory); sync callers are released as cancelled-by-run.
    UiCall c;
    while (pop(&c)) run_call(c, true);
}

bool browser_post_to_ui(void (*fn)(void*), void* user) {
    if (!fn) return false;
    return push(UiCall{ fn, user, nullptr });
}

bool browser_run_on_ui(void (*fn)(void*), void* user, u32 timeout_ms) {
    if (!fn) return false;
    if (cef_on_ui_thread()) {
        fn(user);
        return true;
    }
    SyncState* s = (SyncState*)malloc(sizeof(SyncState));
    if (!s) return false;
    s->state.store(CALL_PENDING);
    s->refs.store(2);
    s->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!s->done) { free(s); return false; }
    if (!push(UiCall{ fn, user, s })) {
        CloseHandle(s->done);
        free(s);
        return false;
    }
    bool ran = WaitForSingleObject(s->done, timeout_ms) == WAIT_OBJECT_0;
    if (!ran) {
        u32 expect = CALL_PENDING;
        if (!s->state.compare_exchange_strong(expect, CALL_CANCELLED)) {
            WaitForSingleObject(s->done, INFINITE);     // already running: it is short, wait for it
            ran = true;
        }
    }
    sync_release(s);
    return ran;
}
