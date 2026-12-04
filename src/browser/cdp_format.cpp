// CDP console / network event formatting (cdp_format.h).
#include "browser/cdp_format.h"
#include "core/json.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

constexpr u32 LINE_MAX_BYTES = 2000;

static void put(Vec<char>* out, const char* s) { buf_append(out, s, (u32)strlen(s)); }

// Appends up to the first newline of `s` (or all of it when `multiline`, newlines shown as " | ").
static void put_line(Vec<char>* out, const char* s, bool multiline) {
    for (; *s; ++s) {
        if (*s == '\r') continue;
        if (*s == '\n') {
            if (!multiline) return;
            put(out, " | ");
            continue;
        }
        buf_append(out, s, 1);
    }
}

static void put_location(Vec<char>* out, const char* url, u64 line0) {
    if (!url || !*url) return;
    char tmp[32];
    put(out, " (");
    put(out, url);
    snprintf(tmp, sizeof(tmp), ":%llu)", (unsigned long long)(line0 + 1));
    put(out, tmp);
}

// RemoteObject → short text.
static void put_remote(Vec<char>* out, const JsonDoc* d, u32 obj) {
    const char* type = json_str(d, json_get(d, obj, "type"));
    const u32 value = json_get(d, obj, "value");
    const u32 desc = json_get(d, obj, "description");
    if (!strcmp(type, "string")) put_line(out, json_str(d, value), true);
    else if (!strcmp(type, "undefined")) put(out, "undefined");
    else if (json_kind(d, desc) == JSON_STRING) put_line(out, json_str(d, desc), false);
    else if (json_kind(d, value) == JSON_TRUE) put(out, "true");
    else if (json_kind(d, value) == JSON_FALSE) put(out, "false");
    else if (json_kind(d, value) == JSON_NULL && json_get(d, obj, "subtype") != JSON_NONE) put(out, "null");
    else if (json_kind(d, value) == JSON_NUMBER) put(out, json_str(d, value));
    else put(out, json_kind(d, json_get(d, obj, "className")) == JSON_STRING ? json_str(d, json_get(d, obj, "className")) : type);
}

static void cut(Vec<char>* out, u32 start) {
    if (out->count - start <= LINE_MAX_BYTES) return;
    u32 n = start + LINE_MAX_BYTES;
    while (n > start && ((u8)out->data[n] & 0xC0) == 0x80) --n;      // code point boundary
    out->count = n;
    put(out, "\xE2\x80\xA6");
}

bool cdp_format_console(const char* method, const char* params, u32 len, Vec<char>* out) {
    if (!method || !params) return false;
    const bool api = !strcmp(method, "Runtime.consoleAPICalled");
    const bool exc = !strcmp(method, "Runtime.exceptionThrown");
    const bool log = !strcmp(method, "Log.entryAdded");
    if (!api && !exc && !log) return false;
    JsonDoc d = {};
    if (!json_parse(&d, params, len) || json_kind(&d, 0) != JSON_OBJECT) {
        json_free(&d);
        return false;
    }
    const u32 start = out->count;
    if (api) {
        const char* type = json_str(&d, json_get(&d, 0, "type"));
        put(out, "[");
        put(out, !strcmp(type, "warning") ? "warn" : *type ? type : "log");
        put(out, "]");
        const u32 args = json_get(&d, 0, "args");
        if (json_kind(&d, args) == JSON_ARRAY)
            for (u32 a = json_node(&d, args)->first; a != JSON_NONE; a = json_node(&d, a)->next) {
                put(out, " ");
                put_remote(out, &d, a);
            }
        const u32 frames = json_get(&d, json_get(&d, 0, "stackTrace"), "callFrames");
        if (json_kind(&d, frames) == JSON_ARRAY && json_node(&d, frames)->first != JSON_NONE) {
            const u32 f = json_node(&d, frames)->first;
            u64 line = 0;
            json_u64(&d, json_get(&d, f, "lineNumber"), &line);
            put_location(out, json_str(&d, json_get(&d, f, "url")), line);
        }
    } else if (exc) {
        const u32 det = json_get(&d, 0, "exceptionDetails");
        put(out, "[exception] ");
        const u32 ex = json_get(&d, det, "exception");
        const u32 desc = json_get(&d, ex, "description");
        const char* text = json_str(&d, json_get(&d, det, "text"));
        if (json_kind(&d, desc) == JSON_STRING) {
            if (*text && strncmp(json_str(&d, desc), text, strlen(text)) != 0) { put(out, text); put(out, " "); }
            put_line(out, json_str(&d, desc), false);
        } else {
            put(out, *text ? text : "exception");
            if (json_kind(&d, ex) == JSON_OBJECT) { put(out, " "); put_remote(out, &d, ex); }
        }
        u64 line = 0;
        json_u64(&d, json_get(&d, det, "lineNumber"), &line);
        put_location(out, json_str(&d, json_get(&d, det, "url")), line);
    } else {
        const u32 e = json_get(&d, 0, "entry");
        const char* lvl = json_str(&d, json_get(&d, e, "level"));
        put(out, "[");
        put(out, *lvl ? lvl : "log");
        put(out, "] ");
        put_line(out, json_str(&d, json_get(&d, e, "text")), true);
        u64 line = 0;
        json_u64(&d, json_get(&d, e, "lineNumber"), &line);
        put_location(out, json_str(&d, json_get(&d, e, "url")), line);
    }
    cut(out, start);
    json_free(&d);
    return true;
}

// ---- network log ------------------------------------------------------------------------------------------

static NetEntry* net_find(NetLog* log, const char* id) {
    for (u32 i = log->count; i-- > 0;) {      // newest first: redirects reuse the requestId
        NetEntry* e = &log->e[(log->head + i) % NET_LOG_MAX];
        if (!strcmp(e->id, id)) return e;
    }
    return nullptr;
}

static NetEntry* net_add(NetLog* log) {
    if (log->count == NET_LOG_MAX) {
        log->head = (log->head + 1) % NET_LOG_MAX;
        --log->count;
    }
    NetEntry* e = &log->e[(log->head + log->count++) % NET_LOG_MAX];
    memset(e, 0, sizeof(*e));
    return e;
}

bool net_log_event(NetLog* log, const char* method, const char* params, u32 len) {
    if (!method || !params || strncmp(method, "Network.", 8) != 0) return false;
    const char* m = method + 8;
    const bool sent = !strcmp(m, "requestWillBeSent"), resp = !strcmp(m, "responseReceived");
    const bool fin = !strcmp(m, "loadingFinished"), fail = !strcmp(m, "loadingFailed");
    if (!sent && !resp && !fin && !fail) return false;
    JsonDoc d = {};
    if (!json_parse(&d, params, len) || json_kind(&d, 0) != JSON_OBJECT) {
        json_free(&d);
        return false;
    }
    const char* id = json_str(&d, json_get(&d, 0, "requestId"));
    bool changed = false;
    if (*id) {
        NetEntry* e = net_find(log, id);
        if (sent) {
            // A redirect reuses the requestId: the earlier hop ends with its redirect status.
            const u32 redirect = json_get(&d, 0, "redirectResponse");
            if (e && json_kind(&d, redirect) == JSON_OBJECT) {
                u64 st = 0;
                json_u64(&d, json_get(&d, redirect, "status"), &st);
                e->status = (u32)st;
                e->finished = true;
                e = nullptr;
            }
            if (!e) e = net_add(log);
            const u32 req = json_get(&d, 0, "request");
            str_copy(e->id, sizeof(e->id), id);
            str_copy(e->method, sizeof(e->method), json_str(&d, json_get(&d, req, "method")));
            str_copy(e->url, sizeof(e->url), json_str(&d, json_get(&d, req, "url")));
            str_copy(e->type, sizeof(e->type), json_str(&d, json_get(&d, 0, "type")));
            changed = true;
        } else if (e) {
            if (resp) {
                u64 st = 0;
                json_u64(&d, json_get(&d, json_get(&d, 0, "response"), "status"), &st);
                e->status = (u32)st;
                const char* type = json_str(&d, json_get(&d, 0, "type"));
                if (*type) str_copy(e->type, sizeof(e->type), type);
            } else if (fin) {
                f64 bytes = json_node(&d, json_get(&d, 0, "encodedDataLength")) ? json_node(&d, json_get(&d, 0, "encodedDataLength"))->num : 0;
                e->bytes = bytes > 0 ? (u64)bytes : 0;
                e->finished = true;
            } else {
                e->failed = true;
                bool c = false;
                e->canceled = json_bool(&d, json_get(&d, 0, "canceled"), &c) && c;
                str_copy(e->error, sizeof(e->error), json_str(&d, json_get(&d, 0, "errorText")));
            }
            changed = true;
        }
    }
    json_free(&d);
    return changed;
}

void net_log_format(const NetLog* log, bool failures_only, Vec<char>* out) {
    char tmp[64];
    for (u32 i = 0; i < log->count; ++i) {
        const NetEntry* e = &log->e[(log->head + i) % NET_LOG_MAX];
        const bool bad = e->failed || e->status >= 400;
        if (failures_only && !bad) continue;
        put(out, *e->method ? e->method : "GET");
        if (e->failed) {
            put(out, e->canceled ? " canceled " : " failed ");
            if (*e->error) { put(out, e->error); put(out, " "); }
        } else if (e->status) {
            snprintf(tmp, sizeof(tmp), " %u ", e->status);
            put(out, tmp);
        } else {
            put(out, " pending ");
        }
        put(out, e->url);
        if (*e->type || e->finished) {
            put(out, " (");
            put(out, *e->type ? e->type : "?");
            if (e->finished && !e->failed) {
                snprintf(tmp, sizeof(tmp), ", %llu B", (unsigned long long)e->bytes);
                put(out, tmp);
            }
            put(out, ")");
        }
        put(out, "\n");
    }
}

u32 net_log_pending(const NetLog* log) {
    u32 n = 0;
    for (u32 i = 0; i < log->count; ++i) {
        const NetEntry* e = &log->e[(log->head + i) % NET_LOG_MAX];
        if (!e->finished && !e->failed) ++n;
    }
    return n;
}
