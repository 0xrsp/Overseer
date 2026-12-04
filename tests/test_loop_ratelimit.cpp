// Rate limits (agent/ratelimit.h): header parsing per provider, merge, the per-account table, capture by the loop.
#include "test_loop.h"
#include "agent/ratelimit.h"
#include "test.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static void rfc3339(u64 ms, char* out, u32 cap) {
    const time_t t = (time_t)(ms / 1000);
    struct tm g;
    gmtime_s(&g, &t);
    snprintf(out, cap, "%04d-%02d-%02dT%02d:%02d:%02dZ", g.tm_year + 1900, g.tm_mon + 1, g.tm_mday, g.tm_hour, g.tm_min, g.tm_sec);
}

TEST(test_ratelimit_parse, "ratelimit: Anthropic / OpenAI / generic headers, retry-after, garbage") {
    const u64 now = 1796000000000ull;
    RateLimits r;
    char at[40], h[1024];
    rfc3339(now + 30000, at, sizeof(at));
    snprintf(h, sizeof(h),
             "HTTP/1.1 200 OK\r\nanthropic-ratelimit-requests-limit: 50\r\nAnthropic-RateLimit-Requests-Remaining: 49\r\n"
             "anthropic-ratelimit-requests-reset: %s\r\nanthropic-ratelimit-input-tokens-limit: 40000\r\n"
             "anthropic-ratelimit-input-tokens-remaining: 38000\r\nanthropic-ratelimit-input-tokens-reset: %s\r\n\r\n",
             at, at);
    CHECK(ratelimit_parse(h, now, &r));
    CHECK(r.req_limit == 50 && r.req_remaining == 49 && r.tok_limit == 40000 && r.tok_remaining == 38000);
    CHECKF(r.req_reset_ms == now + 30000 - (now + 30000) % 1000, "reset %llu", (unsigned long long)r.req_reset_ms);
    CHECK(r.time_ms == now && r.retry_after_ms == 0);
    // "tokens" (most restrictive) wins over input-tokens.
    CHECK(ratelimit_parse("anthropic-ratelimit-tokens-remaining: 7\r\nanthropic-ratelimit-input-tokens-remaining: 9\r\n", now, &r));
    CHECK(r.tok_remaining == 7 && r.req_remaining == -1);

    CHECK(ratelimit_parse("x-ratelimit-limit-requests: 500\r\nx-ratelimit-remaining-requests: 499\r\nx-ratelimit-reset-requests: 120ms\r\n"
                          "x-ratelimit-limit-tokens: 30000\r\nx-ratelimit-remaining-tokens: 29000\r\nx-ratelimit-reset-tokens: 6m0s\r\n",
                          now, &r));
    CHECK(r.req_limit == 500 && r.req_remaining == 499 && r.req_reset_ms == now + 120);
    CHECK(r.tok_remaining == 29000 && r.tok_reset_ms == now + 360000);
    CHECK(ratelimit_parse("x-ratelimit-reset-tokens: 1h2m3.5s\r\n", now, &r) && r.tok_reset_ms == now + 3723500);

    // Generic (OpenRouter-style): epoch ms reset.
    snprintf(h, sizeof(h), "X-RateLimit-Limit: 20\r\nX-RateLimit-Remaining: 3\r\nX-RateLimit-Reset: %llu\r\n", (unsigned long long)(now + 5000));
    CHECK(ratelimit_parse(h, now, &r) && r.req_limit == 20 && r.req_remaining == 3 && r.req_reset_ms == now + 5000);

    CHECK(ratelimit_parse("retry-after: 12\r\n", now, &r) && r.retry_after_ms == 12000 && r.req_remaining == -1);
    CHECK(ratelimit_parse("retry-after-ms: 250\r\nretry-after: 9\r\n", now, &r) && r.retry_after_ms == 250);

    // Garbage: ignored fields, nothing usable → false.
    CHECK(!ratelimit_parse("x-ratelimit-remaining-requests: -5\r\nx-ratelimit-reset-requests: soon\r\nretry-after: Wed, 21 Oct 2015 07:28:00 GMT\r\n",
                           now, &r));
    CHECK(r.time_ms == 0);
    CHECK(!ratelimit_parse("content-type: text/event-stream\r\n", now, &r));
    CHECK(!ratelimit_parse(nullptr, now, &r));
    CHECK(!ratelimit_parse("x-ratelimit-remaining-requests: 99999999999999999999999\r\n", now, &r));
    CHECK(ratelimit_parse("anthropic-ratelimit-requests-remaining: 4\r\nanthropic-ratelimit-requests-reset: 2026-13-45T99:00:00Z\r\n", now, &r));
    CHECK(r.req_remaining == 4 && r.req_reset_ms == 0);
}

TEST(test_ratelimit_merge_table, "ratelimit: merge keeps unreported fields; per-account table; describe") {
    const u64 now = 1796000000000ull;
    RateLimits a, b;
    CHECK(ratelimit_parse("x-ratelimit-limit-requests: 10\r\nx-ratelimit-remaining-requests: 9\r\nx-ratelimit-remaining-tokens: 500\r\n", now, &a));
    CHECK(ratelimit_parse("x-ratelimit-remaining-requests: 8\r\n", now + 1000, &b));
    RateLimits m = {};
    ratelimit_merge(&m, &a);
    ratelimit_merge(&m, &b);
    CHECK(m.req_remaining == 8 && m.req_limit == 10 && m.tok_remaining == 500 && m.time_ms == now + 1000);

    ratelimit_forget(777001);
    RateLimits got;
    CHECK(!ratelimit_get(777001, &got));
    ratelimit_store(777001, &a);
    ratelimit_store(777001, &b);
    CHECK(ratelimit_get(777001, &got) && got.req_remaining == 8 && got.tok_remaining == 500);
    ratelimit_forget(777001);
    CHECK(!ratelimit_get(777001, &got));

    char text[256];
    RateLimits d;
    CHECK(ratelimit_parse("x-ratelimit-limit-requests: 50\r\nx-ratelimit-remaining-requests: 45\r\nx-ratelimit-reset-requests: 12s\r\n"
                          "x-ratelimit-limit-tokens: 40000\r\nx-ratelimit-remaining-tokens: 38200\r\n",
                          now, &d));
    ratelimit_describe(&d, now, text, sizeof(text));
    CHECKF(strstr(text, "Requests 45 / 50 left (resets in 12 s)") && strstr(text, "Tokens 38k / 40k left"), "%s", text);
    RateLimits none = {};
    ratelimit_describe(&none, now, text, sizeof(text));
    CHECK(text[0] == 0);
}

TEST(test_loop_ratelimit_capture, "loop: rate-limit headers reach SessStatus and the account table") {
    LoopEnv e;
    CHECK(lenv_init(&e, "ratelimit"));
    Vec<char> sse = {};
    sse_answer(&sse, "limited");
    lsrv_push(e.srv, 200, "anthropic-ratelimit-requests-limit: 60\r\nanthropic-ratelimit-requests-remaining: 59\r\n"
                          "anthropic-ratelimit-tokens-limit: 80000\r\nanthropic-ratelimit-tokens-remaining: 79000\r\n", sse.data);
    ratelimit_forget(e.acct.id);
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(sess_send(s, "hi", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s));
    sess_lock_read(s);
    const RateLimits* l = &sess_status(s)->limits;
    CHECK(l->time_ms && l->req_limit == 60 && l->req_remaining == 59 && l->tok_limit == 80000 && l->tok_remaining == 79000);
    sess_unlock_read(s);
    RateLimits got;
    CHECK(ratelimit_get(e.acct.id, &got) && got.req_remaining == 59);
    ratelimit_forget(e.acct.id);
    sess_close(s);
    vec_free(&sse);
    lenv_free(&e);
}
