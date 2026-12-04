// Agent views over the CDP event ring (cdp_events.h).
#include "browser/cdp_events.h"
#include "browser/cdp_format.h"
#include "browser/cdp_msg.h"
#include "core/json.h"
#include "core/str.h"
#include <stdlib.h>
#include <string.h>

static u32 skip_ws(const char* s, u32 len, u32 i) {
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    return i;
}

static u64 parse_u64(const char* s, u32 len) {
    u64 v = 0;
    for (u32 i = 0; i < len && s[i] >= '0' && s[i] <= '9'; ++i) v = v * 10 + (u64)(s[i] - '0');
    return v;
}

// One line {"k":v,...}: the members we need, found with a top-level scan (params may be large).
static bool parse_line(const char* s, u32 len, CdpEventLine* out) {
    *out = {};
    u32 i = skip_ws(s, len, 0);
    if (i >= len || s[i] != '{') return false;
    ++i;
    bool have_method = false;
    for (;;) {
        i = skip_ws(s, len, i);
        if (i < len && s[i] == '}') break;
        if (i >= len || s[i] != '"') return false;
        const u32 ks = i + 1;
        const u32 ke = json_skip_value(s, len, i);
        if (ke == ~0u) return false;
        const u32 klen = ke - ks - 1;
        i = skip_ws(s, len, ke);
        if (i >= len || s[i] != ':') return false;
        const u32 vs = skip_ws(s, len, i + 1);
        const u32 ve = json_skip_value(s, len, vs);
        if (ve == ~0u) return false;
        const char* k = s + ks;
        if (klen == 3 && !memcmp(k, "seq", 3)) out->seq = parse_u64(s + vs, ve - vs);
        else if (klen == 4 && !memcmp(k, "time", 4)) out->time_ms = (i64)parse_u64(s + vs, ve - vs);
        else if (klen == 6 && !memcmp(k, "method", 6) && s[vs] == '"') {
            const u32 n = ve - vs - 2;
            if (n >= sizeof(out->method)) return false;
            memcpy(out->method, s + vs + 1, n);
            out->method[n] = 0;
            have_method = true;
        } else if (klen == 6 && !memcmp(k, "params", 6)) {
            out->params = s + vs;
            out->params_len = ve - vs;
        }
        i = skip_ws(s, len, ve);
        if (i < len && s[i] == ',') { ++i; continue; }
        if (i < len && s[i] == '}') break;
        return false;
    }
    return have_method && out->seq && out->params;
}

bool cdp_event_next(const char* buf, u32 len, u32* pos, CdpEventLine* out) {
    while (buf && *pos < len) {
        const u32 start = *pos;
        u32 e = start;
        while (e < len && buf[e] != '\n') ++e;
        *pos = e < len ? e + 1 : len;
        if (e > start && parse_line(buf + start, e - start, out)) return true;
    }
    return false;
}

// ---- console ----------------------------------------------------------------------------------------------

bool console_level_parse(const char* s, u8* out) {
    if (!s) return false;
    if (str_ieq(s, "debug") || str_ieq(s, "all") || str_ieq(s, "verbose")) *out = CON_DEBUG;
    else if (str_ieq(s, "info") || str_ieq(s, "log")) *out = CON_INFO;
    else if (str_ieq(s, "warning") || str_ieq(s, "warn")) *out = CON_WARNING;
    else if (str_ieq(s, "error") || str_ieq(s, "errors")) *out = CON_ERROR;
    else return false;
    return true;
}

// Level and timestamp text ("" when absent) of a console event; false for other events.
static bool console_event_info(const CdpEventLine* e, u8* level, char* ts, u32 ts_cap) {
    const bool api = !strcmp(e->method, "Runtime.consoleAPICalled");
    const bool log = !strcmp(e->method, "Log.entryAdded");
    const bool exc = !strcmp(e->method, "Runtime.exceptionThrown");
    if (!api && !log && !exc) return false;
    JsonDoc d = {};
    *level = exc ? CON_ERROR : CON_INFO;
    ts[0] = 0;
    if (json_parse(&d, e->params, e->params_len)) {
        const u32 base = log ? json_get(&d, 0, "entry") : 0;
        const char* t = api ? json_str(&d, json_get(&d, 0, "type")) : log ? json_str(&d, json_get(&d, base, "level")) : "";
        if (!strcmp(t, "error") || !strcmp(t, "assert")) *level = CON_ERROR;
        else if (!strcmp(t, "warning")) *level = CON_WARNING;
        else if (!strcmp(t, "debug") || !strcmp(t, "verbose")) *level = CON_DEBUG;
        const u32 tn = json_get(&d, base, "timestamp");
        if (json_kind(&d, tn) == JSON_NUMBER) str_copy(ts, ts_cap, json_str(&d, tn));
    }
    json_free(&d);
    return true;
}

static u64 fnv1a(u64 h, const char* s, u32 n) {
    for (u32 i = 0; i < n; ++i) h = (h ^ (u8)s[i]) * 1099511628211ull;
    return h;
}

static void put_repeat(Vec<char>* out, u32 rep) {
    if (rep > 1) buf_printf(out, " (\xC3\x97%u)", rep);
    buf_append(out, "\n", 1);
}

void console_collect(const char* events, u32 len, u64 after_seq, u8 min_level, u32 max_bytes, Vec<char>* out,
                     ConsoleSummary* sum) {
    const u64 keep_seq = sum->last_seq;
    *sum = {};
    sum->last_seq = keep_seq;
    Vec<char> line = {}, prev = {};
    Vec<u64> seen = {};
    u32 rep = 0, used = 0;
    bool full = false;
    CdpEventLine e;
    for (u32 pos = 0; cdp_event_next(events, len, &pos, &e);) {
        u8 level;
        char ts[40];
        if (!console_event_info(&e, &level, ts, sizeof(ts))) continue;
        line.count = 0;
        if (e.params_len == 4 && !memcmp(e.params, "null", 4)) buf_printf(&line, "[%s] (message too large to show)", level == CON_ERROR ? "error" : "log");
        else if (!cdp_format_console(e.method, e.params, e.params_len, &line)) continue;
        if (ts[0]) {
            const u64 key = fnv1a(fnv1a(14695981039346656037ull, ts, (u32)strlen(ts)), line.data, line.count);
            bool dup = false;
            for (u32 k = 0; k < seen.count && !dup; ++k) dup = seen.data[k] == key;
            if (dup) continue;
            vec_push(&seen, key);
        }
        if (e.seq <= after_seq) continue;
        if (e.seq > sum->last_seq) sum->last_seq = e.seq;
        if (level == CON_ERROR) ++sum->errors;
        if (level == CON_WARNING) ++sum->warnings;
        if (level < min_level) {
            ++sum->filtered;
            continue;
        }
        if (rep && !full && line.count == prev.count && !memcmp(line.data, prev.data, line.count)) {
            ++rep;
            continue;
        }
        if (full || used + line.count + 1 > max_bytes) {
            full = true;
            ++sum->omitted;
            continue;
        }
        if (rep) put_repeat(out, rep);
        buf_append(out, line.data, line.count);
        used += line.count + 1;
        prev.count = 0;
        buf_append(&prev, line.data, line.count);
        rep = 1;
        ++sum->shown;
    }
    if (rep) put_repeat(out, rep);
    if (out->count && vec_reserve(out, out->count + 1)) out->data[out->count] = 0;
    vec_free(&line);
    vec_free(&prev);
    vec_free(&seen);
}

// ---- network ----------------------------------------------------------------------------------------------

// Feeds every Network.* event; returns the log of requests started after after_seq as a view (head / count
// adjusted) in `view`. Both are caller-allocated.
static void net_build(const char* events, u32 len, u64 after_seq, NetLog* log, NetLog* view, u64* last_seq) {
    memset(log, 0, sizeof(*log));
    u32 first = 0, dropped = 0;
    bool split = false;
    CdpEventLine e;
    for (u32 pos = 0; cdp_event_next(events, len, &pos, &e);) {
        if (strncmp(e.method, "Network.", 8) != 0) continue;
        if (!split && e.seq > after_seq) {
            split = true;
            first = log->count;
        }
        if (last_seq && e.seq > *last_seq) *last_seq = e.seq;
        const u32 head = log->head;
        net_log_event(log, e.method, e.params, e.params_len);
        if (split && log->head != head) dropped += (log->head + NET_LOG_MAX - head) % NET_LOG_MAX;
    }
    if (!split) first = log->count;
    const u32 skip = first > dropped ? first - dropped : 0;
    *view = *log;
    view->head = (log->head + skip) % NET_LOG_MAX;
    view->count = log->count - (skip < log->count ? skip : log->count);
}

static bool net_bad(const NetEntry* e) { return e->failed || e->status >= 400; }

void net_collect(const char* events, u32 len, u64 after_seq, bool failures_only, u32 max_bytes, Vec<char>* out,
                 NetSummary* sum) {
    const u64 keep_seq = sum->last_seq;
    *sum = {};
    sum->last_seq = keep_seq;
    NetLog* log = (NetLog*)malloc(sizeof(NetLog));
    NetLog* view = (NetLog*)malloc(sizeof(NetLog));
    if (!log || !view) {
        free(log);
        free(view);
        return;
    }
    net_build(events, len, after_seq, log, view, &sum->last_seq);
    sum->total = view->count;
    for (u32 i = 0; i < view->count; ++i)
        if (net_bad(&view->e[(view->head + i) % NET_LOG_MAX])) ++sum->failed;
    Vec<char> all = {};
    net_log_format(view, failures_only, &all);
    u32 used = 0, omitted = 0;
    for (u32 i = 0; i < all.count;) {
        u32 e = i;
        while (e < all.count && all.data[e] != '\n') ++e;
        const u32 n = e - i + 1;
        if (omitted || used + n > max_bytes) ++omitted;
        else {
            buf_append(out, all.data + i, e - i);
            buf_append(out, "\n", 1);
            used += n;
            ++sum->shown;
        }
        i = e + 1;
    }
    if (omitted) buf_printf(out, "[%u more requests not shown]\n", omitted);
    if (out->count && vec_reserve(out, out->count + 1)) out->data[out->count] = 0;
    vec_free(&all);
    free(log);
    free(view);
}

u32 net_pending(const char* events, u32 len, u64 after_seq) {
    NetLog* log = (NetLog*)malloc(sizeof(NetLog));
    NetLog* view = (NetLog*)malloc(sizeof(NetLog));
    u32 n = 0;
    if (log && view) {
        net_build(events, len, after_seq, log, view, nullptr);
        for (u32 i = 0; i < view->count; ++i) {
            const NetEntry* e = &view->e[(view->head + i) % NET_LOG_MAX];
            if (!e->finished && !e->failed && strcmp(e->type, "EventSource") != 0) ++n;
        }
    }
    free(log);
    free(view);
    return n;
}

// ---- page lifecycle ---------------------------------------------------------------------------------------

u64 cdp_last_main_navigation(const char* events, u32 len) {
    u64 seq = 0;
    CdpEventLine e;
    for (u32 pos = 0; cdp_event_next(events, len, &pos, &e);) {
        if (strcmp(e.method, "Page.frameNavigated") != 0) continue;
        JsonDoc d = {};
        if (json_parse(&d, e.params, e.params_len)) {
            const u32 frame = json_get(&d, 0, "frame");
            if (json_kind(&d, frame) == JSON_OBJECT && json_get(&d, frame, "parentId") == JSON_NONE) seq = e.seq;
        }
        json_free(&d);
    }
    return seq;
}

bool cdp_dialog_opened(const char* events, u32 len, u64 after_seq, char* type, u32 type_cap, char* msg, u32 msg_cap,
                       u64* seq) {
    bool found = false;
    CdpEventLine e;
    for (u32 pos = 0; cdp_event_next(events, len, &pos, &e);) {
        if (e.seq <= after_seq || strcmp(e.method, "Page.javascriptDialogOpening") != 0) continue;
        JsonDoc d = {};
        if (json_parse(&d, e.params, e.params_len)) {
            str_copy(type, type_cap, json_str(&d, json_get(&d, 0, "type")));
            str_copy(msg, msg_cap, json_str(&d, json_get(&d, 0, "message")));
            if (seq) *seq = e.seq;
            found = true;
        }
        json_free(&d);
    }
    return found;
}

bool cdp_load_fired(const char* events, u32 len, u64 after_seq) {
    CdpEventLine e;
    for (u32 pos = 0; cdp_event_next(events, len, &pos, &e);)
        if (e.seq > after_seq && !strcmp(e.method, "Page.loadEventFired")) return true;
    return false;
}

bool cdp_document_failed(const char* events, u32 len, u64 after_seq, char* err, u32 cap) {
    bool found = false;
    CdpEventLine e;
    for (u32 pos = 0; cdp_event_next(events, len, &pos, &e);) {
        if (e.seq <= after_seq || strcmp(e.method, "Network.loadingFailed") != 0) continue;
        JsonDoc d = {};
        bool canceled = false;
        if (json_parse(&d, e.params, e.params_len) && !strcmp(json_str(&d, json_get(&d, 0, "type")), "Document") &&
            !(json_bool(&d, json_get(&d, 0, "canceled"), &canceled) && canceled)) {
            str_copy(err, cap, json_str(&d, json_get(&d, 0, "errorText")));
            found = true;
        }
        json_free(&d);
    }
    return found;
}
