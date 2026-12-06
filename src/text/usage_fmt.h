#pragma once
// Usage / effort texts for the GUI: account rows, the composer's status line, message footers, the effort
// selector's "Default" item. Pure (no Windows / ImGui); tests/test_usage_fmt.cpp.
#include "acct/plan_usage.h"
#include "llm/transcript.h"

void ufmt_tokens(u64 n, char* out, u32 cap);            // 950, 1.2k, 38k, 1.2M
void ufmt_cost(u64 micro_usd, char* out, u32 cap);      // "$0.02", "<$0.01", "$12.30"; "" for 0
// Reset time, local: "14:30" within 24 h, "Mon 14:30" within 6 days, else "12 Dec"; "" for 0.
void ufmt_reset(u64 resets_ms, u64 now_ms, char* out, u32 cap);
// Short tag of a window: "5h", "week", "Opus" (a model's weekly window), "extra", or its label.
void ufmt_window_tag(const PlanWindow* w, char* out, u32 cap);

// Account row / dropdown hint of a plan account: "5h 42% · week 18% · resets 14:30" (resets of the 5-hour window,
// else the fullest one); "limit reached · …" after a rejected rate-limit event; "" when nothing is known.
void ufmt_plan_short(const PlanUsage* p, u64 now_ms, char* out, u32 cap);
// Account row / dropdown hint of an API account: "today 1.2M tok · $3.40"; "" when nothing today.
void ufmt_api_short(u64 tokens, u64 cost_micro, char* out, u32 cap);

// The effort selector's "Default" item. Harness (vendor set): "Default (Claude Code decides)", or
// "Default (Claude Code: High)" when the agent reports a concrete current level (agent_level = its display name,
// "" / "Default" = none). Native: "Default (<model default>)".
void ufmt_effort_default(const char* vendor, const char* agent_level, const char* model_default, char* out, u32 cap);

// Local clock time ("08:50") from unix ms; "" for 0.
void ufmt_time(u64 time_ms, char* out, u32 cap);

// Message footer: "Opus 5.5 · high · 1.2k in / 300 out · $0.02 · 08:50" — each piece only when known (effort
// EFF_DEFAULT / no tokens / cost 0 / time 0 are left out).
struct FooterIn {
    const char* model;          // display name; null / "" = none
    u8 effort;                  // Effort the reply ran at; EFF_DEFAULT = not shown
    Usage usage;
    u64 cost_micro;
    u64 time_ms;
};
void ufmt_footer(const FooterIn* in, char* out, u32 cap);

// Composer status line: "ctx 38% · 5h 42% · week 18% · $0.18" — context of the session, the account's plan
// windows (harness) or rate-limit headroom (API: "45/50 req"), the session's tokens when no plan is known, cost.
struct StatusIn {
    u64 ctx_used, ctx_size;     // size 0 = unknown
    const PlanUsage* plan;      // null = none
    u64 session_in, session_out;    // tokens of the session (in = input + cache)
    u64 session_cost_micro;
    i64 req_remaining, req_limit, tok_remaining, tok_limit;     // -1 = not reported
    u64 now_ms;
};
void ufmt_status(const StatusIn* in, char* out, u32 cap);
