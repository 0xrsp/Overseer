#pragma once
// Provider rate limits (DESIGN.md §4 usage): parsed from response headers by the agent loop, kept per session
// (SessStatus.limits) and in a process-wide table of the last values per account for the accounts UI.
//
// Headers read (names case-insensitive):
//   Anthropic   anthropic-ratelimit-{requests,tokens,input-tokens,output-tokens}-{limit,remaining,reset}
//               (reset = RFC 3339 time); "tokens" is the most restrictive, else input-tokens is used
//   OpenAI      x-ratelimit-{limit,remaining,reset}-{requests,tokens} (reset = duration "1s", "6m0s", "20ms")
//   generic     x-ratelimit-limit / -remaining / -reset (requests; reset in seconds, epoch seconds or epoch ms),
//               e.g. OpenRouter / compatible servers
//   any         retry-after (seconds or HTTP date: date ignored), retry-after-ms
// Gemini sends none (quota errors come as 429 bodies), so its sessions show nothing. Header values are untrusted:
// numbers are bounded, garbage is ignored.
#include "core/types.h"

struct RateLimits {
    u64 time_ms;                    // when captured (unix ms); 0 = nothing known
    i64 req_limit, req_remaining;   // -1 = not reported
    i64 tok_limit, tok_remaining;   // -1 = not reported
    u64 req_reset_ms, tok_reset_ms; // unix ms when the window refills; 0 = not reported
    u32 retry_after_ms;             // from the last response that had one (0 = none)
};

// Parses a response's header block ("Name: value\r\n" lines). False (out = empty) when it has no rate-limit or
// retry-after header. `now_ms` turns relative resets into times.
bool ratelimit_parse(const char* headers, u64 now_ms, RateLimits* out);
// Short text for tooltips: "Requests 45 / 50 left (reset in 12 s) · Tokens 38.2k / 40k left (reset in 3 s)".
// Empty when nothing is known.
void ratelimit_describe(const RateLimits* r, u64 now_ms, char* out, u32 cap);
// Replaces `into` with `fresh`, keeping the previous value of a field `fresh` doesn't report (endpoints may send
// only a subset). `into` may be empty (time_ms 0).
void ratelimit_merge(RateLimits* into, const RateLimits* fresh);

// ---- per-account table (thread-safe; any thread) ----
void ratelimit_store(u32 account, const RateLimits* r);
bool ratelimit_get(u32 account, RateLimits* out);     // false when nothing was recorded for the account
void ratelimit_forget(u32 account);
