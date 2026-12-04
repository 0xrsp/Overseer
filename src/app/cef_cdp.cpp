// In-process CDP: send_dev_tools_message + one devtools message observer per tab. Replies are routed to the
// caller by id, events go to subscribers and into a bounded ring per tab (cef_browser.h).
#include "app/cef_internal.h"
#include "app/app.h"
#include "browser/cdp_msg.h"
#include "core/json.h"
#include "core/str.h"
#include "core/timer.h"
#include "include/capi/cef_devtools_message_observer_capi.h"
#include <windows.h>
#include <stdio.h>

namespace {
struct Observer { cef_dev_tools_message_observer_t cef; CefRefCount rc; };
struct Pending {
    u64 id;                 // 0 = free
    u32 tab;
    CdpResultFn fn;         // null: reply dropped (domain enables)
    void* user;
};
struct RingEntry {
    u64 seq;
    i64 time_ms;
    char method[56];
    char* params;           // malloc'ed, null when truncated
    u32 len;
};
struct Ring {
    u32 tab;
    RingEntry e[CDP_RING_EVENTS];
    u32 head, count;
};
struct Sub {
    u32 id, tab;
    char prefix[56];
    CdpEventFn fn;
    void* user;
};
constexpr u32 PENDING_MAX = 512;
constexpr u32 SUBS_MAX = 32;
}  // namespace

static Observer s_obs;
static Pending s_pending[PENDING_MAX];
static u64 s_next_msg = 1;
static Ring s_rings[BROWSER_MAX_TABS];              // indexed like g_cef_tabs
static SRWLOCK s_ring_lock = SRWLOCK_INIT;
static std::atomic<u64> s_seq{ 0 };
static Sub s_subs[SUBS_MAX];
static u32 s_next_sub = 1;

static i64 unix_ms() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const u64 t = ((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (i64)((t - 116444736000000000ull) / 10000);
}

static void finish(Pending* p, bool ok, const char* json, u32 len) {
    const Pending c = *p;
    *p = {};
    if (c.fn) c.fn(c.user, c.tab, ok, json, len);
}

static void fail_local(Pending* p, const char* msg) {
    char buf[256];
    const int n = snprintf(buf, sizeof(buf), "{\"message\":\"%s\"}", msg);
    finish(p, false, buf, (u32)n);
}

// ---- events -----------------------------------------------------------------------------------------------

static bool ringed(const char* m) {
    if (!strncmp(m, "Network.", 8))
        return strcmp(m, "Network.dataReceived") != 0 && !strstr(m, "ExtraInfo");
    return !strcmp(m, "Runtime.consoleAPICalled") || !strcmp(m, "Runtime.exceptionThrown") ||
           !strcmp(m, "Log.entryAdded") || !strcmp(m, "Page.loadEventFired") || !strcmp(m, "Page.frameNavigated") ||
           !strcmp(m, "Page.javascriptDialogOpening") || !strcmp(m, "Page.domContentEventFired");
}

static void ring_push(u32 slot, u32 tab, const char* method, const char* params, u32 len) {
    char* copy = nullptr;
    if (len <= CDP_EVENT_MAX) {
        copy = (char*)malloc(len + 1);
        if (copy) {
            memcpy(copy, params, len);
            copy[len] = 0;
        }
    }
    AcquireSRWLockExclusive(&s_ring_lock);
    Ring* r = &s_rings[slot];
    if (r->tab != tab) {
        for (u32 i = 0; i < r->count; ++i) free(r->e[(r->head + i) % CDP_RING_EVENTS].params);
        *r = {};
        r->tab = tab;
    }
    if (r->count == CDP_RING_EVENTS) {
        free(r->e[r->head].params);
        r->head = (r->head + 1) % CDP_RING_EVENTS;
        --r->count;
    }
    RingEntry* e = &r->e[(r->head + r->count++) % CDP_RING_EVENTS];
    e->seq = s_seq.fetch_add(1) + 1;
    e->time_ms = unix_ms();
    str_copy(e->method, sizeof(e->method), method);
    e->params = copy;
    e->len = copy ? len : 0;
    ReleaseSRWLockExclusive(&s_ring_lock);
}

static void ring_clear(u32 slot) {
    AcquireSRWLockExclusive(&s_ring_lock);
    Ring* r = &s_rings[slot];
    for (u32 i = 0; i < r->count; ++i) free(r->e[(r->head + i) % CDP_RING_EVENTS].params);
    *r = {};
    ReleaseSRWLockExclusive(&s_ring_lock);
}

u64 cdp_events_last_seq() { return s_seq.load(); }

u32 cdp_events_read(u32 tab, u64 after_seq, const char* prefix, Vec<char>* out, u64* last_seq) {
    u32 n = 0;
    const size_t plen = prefix ? strlen(prefix) : 0;
    AcquireSRWLockShared(&s_ring_lock);
    for (const Ring& r : s_rings) {
        if (!tab || r.tab != tab) continue;
        for (u32 i = 0; i < r.count; ++i) {
            const RingEntry& e = r.e[(r.head + i) % CDP_RING_EVENTS];
            if (e.seq <= after_seq || (plen && strncmp(e.method, prefix, plen) != 0)) continue;
            buf_printf(out, "{\"seq\":%llu,\"tab\":%u,\"time\":%lld,\"method\":\"%s\",\"params\":", (unsigned long long)e.seq, tab,
                       (long long)e.time_ms, e.method);
            if (e.params) buf_append(out, e.params, e.len);
            else buf_append(out, "null,\"truncated\":true", 21);
            buf_append(out, "}\n", 2);
            if (last_seq && e.seq > *last_seq) *last_seq = e.seq;
            ++n;
        }
    }
    ReleaseSRWLockShared(&s_ring_lock);
    if (out->count && vec_reserve(out, out->count + 1)) out->data[out->count] = 0;
    return n;
}

u32 cdp_subscribe(u32 tab, const char* prefix, CdpEventFn fn, void* user) {
    if (!fn) return 0;
    for (Sub& s : s_subs) {
        if (s.id) continue;
        s = {};
        s.id = s_next_sub++;
        s.tab = tab;
        str_copy(s.prefix, sizeof(s.prefix), prefix ? prefix : "");
        s.fn = fn;
        s.user = user;
        return s.id;
    }
    return 0;
}

void cdp_unsubscribe(u32 id) {
    for (Sub& s : s_subs)
        if (id && s.id == id) s = {};
}

// ---- observer ---------------------------------------------------------------------------------------------

static int CEF_CALLBACK on_dev_tools_message(cef_dev_tools_message_observer_t*, cef_browser_t* b, const void* msg, size_t size) {
    CefTab* t = cef_tab_by_browser(b);
    cef_release(b);
    if (!t || !msg || size > 0xFFFFFFF0u) return 1;
    const char* s = (const char*)msg;
    const u32 len = (u32)size;
    CdpMsg m;
    if (!cdp_msg_parse(s, len, &m)) return 1;
    if (m.has_id) {
        for (Pending& p : s_pending) {
            if (p.id != m.id) continue;
            if (m.error.len) finish(&p, false, s + m.error.off, m.error.len);
            else if (m.result.len) finish(&p, true, s + m.result.off, m.result.len);
            else finish(&p, true, "{}", 2);
            break;
        }
        return 1;
    }
    if (!m.method.len || m.method.len >= 56 || m.session_id.len) return 1;
    char method[56];
    memcpy(method, s + m.method.off, m.method.len);
    method[m.method.len] = 0;
    const char* params = m.params.len ? s + m.params.off : "{}";
    const u32 plen = m.params.len ? m.params.len : 2;
    const u32 tab = t->id, slot = (u32)(t - g_cef_tabs);
    if (ringed(method)) ring_push(slot, tab, method, params, plen);
    for (Sub& sub : s_subs) {
        if (!sub.id || (sub.tab && sub.tab != tab) || strncmp(method, sub.prefix, strlen(sub.prefix)) != 0) continue;
        sub.fn(sub.user, tab, method, params, plen);
    }
    return 1;
}

// ---- calls ------------------------------------------------------------------------------------------------

static bool method_ok(const char* m) {
    if (!m || !*m || strlen(m) > 80) return false;
    for (const char* p = m; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '_'))
            return false;
    return true;
}

static bool params_ok(const char* p, u32* len) {
    *len = p ? (u32)strlen(p) : 0;
    if (!*len) return true;
    u32 i = 0;
    while (i < *len && (p[i] == ' ' || p[i] == '\n' || p[i] == '\r' || p[i] == '\t')) ++i;
    if (i == *len) { *len = 0; return true; }
    if (p[i] != '{') return false;
    u32 end = json_skip_value(p, *len, i);
    if (end == ~0u) return false;
    while (end < *len && (p[end] == ' ' || p[end] == '\n' || p[end] == '\r' || p[end] == '\t')) ++end;
    return end == *len;
}

static bool send_raw(CefTab* t, u64 id, const char* method, const char* params, u32 plen) {
    Vec<char> msg = {};
    buf_printf(&msg, "{\"id\":%llu,\"method\":\"%s\",\"params\":", (unsigned long long)id, method);
    if (plen) buf_append(&msg, params, plen);
    else buf_append(&msg, "{}", 2);
    buf_append(&msg, "}", 1);
    const bool ok = t->host->send_dev_tools_message(t->host, msg.data, msg.count) != 0;
    vec_free(&msg);
    return ok;
}

bool cdp_call(u32 tab, const char* method, const char* params_json, CdpResultFn fn, void* user) {
    if (browser_state() != BROWSER_READY || !cef_on_ui_thread()) return false;
    CefTab* t = cef_tab_by_id(tab);
    u32 plen = 0;
    if (!t || !t->host || !method_ok(method) || !params_ok(params_json, &plen)) return false;
    Pending* slot = nullptr;
    for (Pending& p : s_pending)
        if (!p.id) { slot = &p; break; }
    if (!slot) {
        // Full: the oldest call (lowest id) is failed to make room.
        slot = &s_pending[0];
        for (Pending& p : s_pending)
            if (p.id < slot->id) slot = &p;
        fail_local(slot, "dropped: too many CDP calls in flight");
    }
    const u64 id = s_next_msg++;
    *slot = Pending{ id, tab, fn, user };
    if (!send_raw(t, id, method, params_json, plen)) {
        *slot = {};
        return false;
    }
    return true;
}

// The tab was created at about:blank: now that its events are on, load the real start URL.
static void on_domains_enabled(void*, u32 tab, bool, const char*, u32) {
    CefTab* t = cef_tab_by_id(tab);
    if (!t || !t->start_url[0]) return;
    char url[sizeof(t->start_url)];
    str_copy(url, sizeof(url), t->start_url);
    t->start_url[0] = 0;
    t->reset_history = true;
    browser_navigate(tab, url);
}

void cef_cdp_attach(CefTab* t) {
    if (!s_obs.cef.base.size) {
        cef_ref_init(&s_obs);
        s_obs.cef.on_dev_tools_message = on_dev_tools_message;
    }
    t->devtools_reg = t->host->add_dev_tools_message_observer(t->host, cef_ref_out(&s_obs.cef));
    cdp_call(t->id, "Runtime.enable", nullptr, nullptr, nullptr);
    cdp_call(t->id, "Network.enable", nullptr, nullptr, nullptr);
    cdp_call(t->id, "Log.enable", nullptr, nullptr, nullptr);     // browser-side messages: CSP, failed loads, ...
    cdp_call(t->id, "Page.enable", nullptr, on_domains_enabled, nullptr);
}

void cef_cdp_detach(CefTab* t) {
    for (Pending& p : s_pending)
        if (p.id && p.tab == t->id) fail_local(&p, "tab closed");
    ring_clear((u32)(t - g_cef_tabs));
    for (Sub& s : s_subs)
        if (s.id && s.tab == t->id) s = {};
}

bool cef_cdp_pending() {
    for (const Pending& p : s_pending)
        if (p.id && p.fn) return true;
    return false;
}

void cef_cdp_shutdown() {
    for (Pending& p : s_pending)
        if (p.id) fail_local(&p, "browser shut down");
    for (u32 i = 0; i < BROWSER_MAX_TABS; ++i) ring_clear(i);
}

// ---- blocking calls ---------------------------------------------------------------------------------------

namespace {
struct SyncCall {
    std::atomic<i32> refs;
    std::atomic<bool> abandoned;
    HANDLE done;                // null for UI-thread callers (they poll `finished`)
    bool finished, ok;
    u32 tab;
    char method[96];
    Vec<char> params, result;
};
}  // namespace

static void sync_release(SyncCall* c) {
    if (c->refs.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    if (c->done) CloseHandle(c->done);
    vec_free(&c->params);
    vec_free(&c->result);
    free(c);
}

static void sync_set(SyncCall* c, bool ok, const char* json, u32 len) {
    c->result.count = 0;
    buf_append(&c->result, json, len);
    if (vec_reserve(&c->result, c->result.count + 1)) c->result.data[c->result.count] = 0;
    c->ok = ok;
    c->finished = true;
    if (c->done) SetEvent(c->done);
}

static void sync_reply(void* user, u32, bool ok, const char* json, u32 len) {
    SyncCall* c = (SyncCall*)user;
    if (!c->abandoned.load()) sync_set(c, ok, json, len);
    sync_release(c);
}

static void sync_send(void* user) {     // on the UI thread
    SyncCall* c = (SyncCall*)user;
    if (c->abandoned.load()) { sync_release(c); return; }
    if (!cdp_call(c->tab, c->method, c->params.count ? c->params.data : nullptr, sync_reply, c)) {
        const char* e = "{\"message\":\"CDP call could not be sent (closed tab, bad method or params)\"}";
        sync_set(c, false, e, (u32)strlen(e));
        sync_release(c);
    }
}

static bool sync_fail(Vec<char>* result, const char* msg) {
    if (result) {
        result->count = 0;
        buf_printf(result, "{\"message\":\"%s\"}", msg);
        if (vec_reserve(result, result->count + 1)) result->data[result->count] = 0;
    }
    return false;
}

bool cdp_call_sync(u32 tab, const char* method, const char* params_json, Vec<char>* result, u32 timeout_ms) {
    if (browser_state() != BROWSER_READY) return sync_fail(result, "browser unavailable");
    if (!method_ok(method)) return sync_fail(result, "bad method name");
    const bool ui = cef_on_ui_thread();
    if (ui && cef_in_pump()) return sync_fail(result, "cdp_call_sync called inside a CEF callback: use cdp_call");
    SyncCall* c = (SyncCall*)calloc(1, sizeof(SyncCall));
    if (!c) return sync_fail(result, "out of memory");
    c->refs.store(2);                   // caller + the send / reply path
    c->tab = tab;
    str_copy(c->method, sizeof(c->method), method);
    if (params_json) {
        buf_append(&c->params, params_json, (u32)strlen(params_json));
        if (vec_reserve(&c->params, c->params.count + 1)) c->params.data[c->params.count] = 0;
    }
    bool finished = false;
    if (ui) {
        // Inline: send, then pump CEF until the reply (we're not inside a CEF callback).
        sync_send(c);
        const f64 t0 = timer_now();
        while (!c->finished && (timer_now() - t0) * 1000.0 < timeout_ms) {
            cef_pump_once();
            if (!c->finished) Sleep(1);
        }
        finished = c->finished;
    } else {
        c->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!c->done || !browser_post_to_ui(sync_send, c)) {
            sync_release(c);
            sync_release(c);
            return sync_fail(result, "UI queue unavailable");
        }
        finished = WaitForSingleObject(c->done, timeout_ms) == WAIT_OBJECT_0;
    }
    bool ok = false;
    if (finished) {
        ok = c->ok;
        if (result) {
            result->count = 0;
            buf_append(result, c->result.data ? c->result.data : "", c->result.count);
            if (vec_reserve(result, result->count + 1)) result->data[result->count] = 0;
        }
    } else {
        c->abandoned.store(true);
        sync_fail(result, "timeout");
    }
    sync_release(c);
    return ok;
}
