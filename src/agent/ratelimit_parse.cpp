// Rate-limit header parsing and the tooltip text (agent/ratelimit.h). Pure: no Win32.
#include "agent/ratelimit.h"
#include "core/str.h"
#include "net/http.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr i64 COUNT_MAX = 1000000000000000ll;       // bound for header numbers (epoch ms fit)
constexpr u64 RESET_MAX_MS = 400ull * 86400 * 1000;  // resets further away than this are ignored

bool get(const char* headers, const char* name, char* out, u32 cap) { return http_header_get(headers, name, out, cap) && out[0]; }

// Non-negative integer ("123", "123.0" tolerated), bounded. -1 when it isn't one.
i64 parse_count(const char* s) {
    if (!s || !(*s >= '0' && *s <= '9')) return -1;
    i64 v = 0;
    for (; *s >= '0' && *s <= '9'; ++s) {
        v = v * 10 + (*s - '0');
        if (v > COUNT_MAX) return -1;
    }
    if (*s == '.') {
        ++s;
        while (*s >= '0' && *s <= '9') ++s;
    }
    return *s ? -1 : v;
}

i64 days_from_civil(i64 y, u32 m, u32 d) {
    y -= m <= 2;
    const i64 era = (y >= 0 ? y : y - 399) / 400;
    const u32 yoe = (u32)(y - era * 400);
    const u32 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (i64)doe - 719468;
}

bool digits(const char* s, u32 n, u32* out) {
    u32 v = 0;
    for (u32 i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (u32)(s[i] - '0');
    }
    *out = v;
    return true;
}

// "2026-12-04T15:30:00Z", "...00.123Z", "...00+01:00". 0 when malformed.
u64 parse_rfc3339(const char* s) {
    u32 y, mo, d, h, mi, se;
    if (strlen(s) < 19 || !digits(s, 4, &y) || s[4] != '-' || !digits(s + 5, 2, &mo) || s[7] != '-' || !digits(s + 8, 2, &d) ||
        (s[10] != 'T' && s[10] != 't' && s[10] != ' ') || !digits(s + 11, 2, &h) || s[13] != ':' || !digits(s + 14, 2, &mi) ||
        s[16] != ':' || !digits(s + 17, 2, &se))
        return 0;
    if (y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || se > 60) return 0;
    const char* p = s + 19;
    u32 frac_ms = 0;
    if (*p == '.') {
        u32 scale = 100;
        for (++p; *p >= '0' && *p <= '9'; ++p) {
            frac_ms += (u32)(*p - '0') * scale;
            scale /= 10;
        }
    }
    i64 offset_s = 0;
    if (*p == '+' || *p == '-') {
        u32 oh, om;
        if (!digits(p + 1, 2, &oh) || p[3] != ':' || !digits(p + 4, 2, &om) || oh > 23 || om > 59) return 0;
        offset_s = (i64)(oh * 3600 + om * 60) * (*p == '-' ? -1 : 1);
    } else if (*p != 'Z' && *p != 'z') {
        return 0;
    }
    const i64 secs = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se - offset_s;
    return secs > 0 ? (u64)secs * 1000 + frac_ms : 0;
}

// Go-style duration "1h2m3.5s", "6m0s", "20ms", "0.5s". Returns ms; false when malformed.
bool parse_duration(const char* s, u64* out_ms) {
    f64 total = 0;
    bool any = false;
    while (*s) {
        if (!((*s >= '0' && *s <= '9') || *s == '.')) return false;
        char* end = nullptr;
        const f64 v = strtod(s, &end);
        if (end == s || !(v >= 0) || v > 1e9) return false;
        s = end;
        f64 unit;
        if (s[0] == 'm' && s[1] == 's') { unit = 1; s += 2; }
        else if (s[0] == 'h') { unit = 3600000; ++s; }
        else if (s[0] == 'm') { unit = 60000; ++s; }
        else if (s[0] == 's') { unit = 1000; ++s; }
        else if (!*s && !any) { unit = 1000; }       // bare number: seconds
        else return false;
        total += v * unit;
        any = true;
    }
    if (!any || total > (f64)RESET_MAX_MS) return false;
    *out_ms = (u64)total;
    return true;
}

// A reset value of any supported form → unix ms (0 = unusable).
u64 parse_reset(const char* s, u64 now_ms) {
    if (!s || !s[0]) return 0;
    u64 at = 0;
    if (strlen(s) >= 19 && s[4] == '-') {
        at = parse_rfc3339(s);
    } else {
        const i64 n = parse_count(s);
        if (n >= 1000000000000ll) at = (u64)n;                    // epoch ms
        else if (n >= 1000000000ll) at = (u64)n * 1000;           // epoch seconds
        else {
            u64 ms;
            if (parse_duration(s, &ms)) at = now_ms + ms;
        }
    }
    if (!at || at + 5000 < now_ms || at > now_ms + RESET_MAX_MS) return 0;
    return at;
}

void fmt_count(char* out, u32 cap, i64 n) {
    if (n >= 10000000) snprintf(out, cap, "%.0fM", (f64)n / 1e6);
    else if (n >= 1000000) snprintf(out, cap, "%.1fM", (f64)n / 1e6);
    else if (n >= 10000) snprintf(out, cap, "%.0fk", (f64)n / 1e3);
    else if (n >= 1000) snprintf(out, cap, "%.1fk", (f64)n / 1e3);
    else snprintf(out, cap, "%lld", (long long)n);
}

void fmt_in(char* out, u32 cap, u64 at, u64 now) {
    const u64 s = at > now ? (at - now + 999) / 1000 : 0;
    if (s < 120) snprintf(out, cap, "%llu s", (unsigned long long)s);
    else if (s < 7200) snprintf(out, cap, "%llu min", (unsigned long long)(s / 60));
    else snprintf(out, cap, "%llu h", (unsigned long long)(s / 3600));
}

void describe_one(char* out, u32 cap, const char* what, i64 limit, i64 remaining, u64 reset, u64 now) {
    if (remaining < 0 && limit < 0) return;
    char a[24] = "?", b[24] = "", when[24] = "";
    if (remaining >= 0) fmt_count(a, sizeof(a), remaining);
    if (limit >= 0) fmt_count(b, sizeof(b), limit);
    if (reset) fmt_in(when, sizeof(when), reset, now);
    char part[160];
    snprintf(part, sizeof(part), "%s%s %s%s%s left%s%s%s", out[0] ? " \xC2\xB7 " : "", what, a, b[0] ? " / " : "", b, when[0] ? " (resets in " : "",
             when, when[0] ? ")" : "");
    str_append(out, cap, part);
}

}  // namespace

bool ratelimit_parse(const char* headers, u64 now_ms, RateLimits* out) {
    *out = {};
    out->req_limit = out->req_remaining = out->tok_limit = out->tok_remaining = -1;
    if (!headers) return false;
    char v[128];
    bool any = false;
    auto count = [&](const char* name, i64* dst) {
        if (get(headers, name, v, sizeof(v))) {
            const i64 n = parse_count(v);
            if (n >= 0) {
                *dst = n;
                any = true;
            }
        }
    };
    auto reset = [&](const char* name, u64* dst) {
        if (get(headers, name, v, sizeof(v))) {
            const u64 at = parse_reset(v, now_ms);
            if (at) {
                *dst = at;
                any = true;
            }
        }
    };
    // Anthropic
    count("anthropic-ratelimit-requests-limit", &out->req_limit);
    count("anthropic-ratelimit-requests-remaining", &out->req_remaining);
    reset("anthropic-ratelimit-requests-reset", &out->req_reset_ms);
    count("anthropic-ratelimit-tokens-limit", &out->tok_limit);
    count("anthropic-ratelimit-tokens-remaining", &out->tok_remaining);
    reset("anthropic-ratelimit-tokens-reset", &out->tok_reset_ms);
    if (out->tok_remaining < 0) {
        count("anthropic-ratelimit-input-tokens-limit", &out->tok_limit);
        count("anthropic-ratelimit-input-tokens-remaining", &out->tok_remaining);
        reset("anthropic-ratelimit-input-tokens-reset", &out->tok_reset_ms);
    }
    // OpenAI
    count("x-ratelimit-limit-requests", &out->req_limit);
    count("x-ratelimit-remaining-requests", &out->req_remaining);
    reset("x-ratelimit-reset-requests", &out->req_reset_ms);
    count("x-ratelimit-limit-tokens", &out->tok_limit);
    count("x-ratelimit-remaining-tokens", &out->tok_remaining);
    reset("x-ratelimit-reset-tokens", &out->tok_reset_ms);
    // Generic (requests)
    if (out->req_remaining < 0) {
        count("x-ratelimit-limit", &out->req_limit);
        count("x-ratelimit-remaining", &out->req_remaining);
        reset("x-ratelimit-reset", &out->req_reset_ms);
    }
    // Retry-After
    if (get(headers, "retry-after-ms", v, sizeof(v))) {
        const i64 n = parse_count(v);
        if (n >= 0 && n <= 3600000) { out->retry_after_ms = (u32)n; any = true; }
    } else if (get(headers, "retry-after", v, sizeof(v))) {
        const i64 n = parse_count(v);
        if (n >= 0 && n <= 3600) { out->retry_after_ms = (u32)n * 1000; any = true; }
    }
    if (!any) {
        *out = {};
        return false;
    }
    out->time_ms = now_ms;
    return true;
}

void ratelimit_merge(RateLimits* into, const RateLimits* fresh) {
    const RateLimits prev = *into;
    *into = *fresh;
    if (!prev.time_ms) return;
    if (into->req_limit < 0) into->req_limit = prev.req_limit;
    if (into->req_remaining < 0) {
        into->req_remaining = prev.req_remaining;
        into->req_reset_ms = prev.req_reset_ms;
    }
    if (into->tok_limit < 0) into->tok_limit = prev.tok_limit;
    if (into->tok_remaining < 0) {
        into->tok_remaining = prev.tok_remaining;
        into->tok_reset_ms = prev.tok_reset_ms;
    }
}

void ratelimit_describe(const RateLimits* r, u64 now_ms, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    if (!r || !r->time_ms) return;
    describe_one(out, cap, "Requests", r->req_limit, r->req_remaining, r->req_reset_ms, now_ms);
    describe_one(out, cap, "Tokens", r->tok_limit, r->tok_remaining, r->tok_reset_ms, now_ms);
    if (r->retry_after_ms) {
        char part[64];
        snprintf(part, sizeof(part), "%sRetry after %.1f s", out[0] ? " \xC2\xB7 " : "", r->retry_after_ms / 1000.0);
        str_append(out, cap, part);
    }
}
