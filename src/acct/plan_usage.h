#pragma once
// Subscription ("plan") usage per account (DESIGN.md §4 usage): what a harness agent reports about the account's
// plan limits — Claude Code's 5-hour / weekly / per-model windows (utilization % + reset time), the last
// rate-limit event, the context of the last turn and the session cost. Native API accounts use acct/usage.h
// (tokens / cost per day) and agent/ratelimit.h (headers) instead.
//
// Sources: usage_update `_meta["_claude/rateLimit"]` during turns (agent/harness_events.cpp), and the adapter's
// local `/usage` command (no model turn) fetched on demand (agent/harness_usage.cpp), parsed by
// plan_parse_usage_text. Codex / Antigravity adapters report nothing of this kind: their accounts get a note.
//
// The store is process-wide, in memory, thread-safe (any thread). Parsing / merging helpers are pure.
#include "core/types.h"

constexpr u32 PLAN_WIN_MAX = 8;

enum PlanWinKind : u8 {
    PW_SESSION,                 // Claude's 5-hour window
    PW_WEEK,                    // weekly, all models
    PW_WEEK_MODEL,              // weekly, one model family (label names it)
    PW_OVERAGE,                 // extra usage / overage
    PW_OTHER,
};

struct PlanWindow {
    u8 kind;                    // PlanWinKind
    char label[48];             // "5-hour", "Weekly", "Weekly · Opus"
    f32 pct;                    // used, 0..100; < 0 = unknown
    u64 resets_ms;              // unix ms; 0 = unknown
    char resets_text[48];       // the reset as the agent wrote it, when it couldn't be read as a time ("" none)
};

enum PlanLimitStatus : u8 { PLS_UNKNOWN, PLS_ALLOWED, PLS_WARNING, PLS_REJECTED };

struct PlanUsage {
    u64 time_ms;                // last change of anything (0 = nothing known)
    char plan[32];              // subscription type as reported ("Max", "Pro"); "" unknown
    PlanWindow win[PLAN_WIN_MAX];
    u32 win_count;
    u64 windows_ms;             // when the windows were last read (/usage) or moved by a rate-limit event
    char extra[96];             // extra-usage line as reported ("" none)
    u8 status;                  // PlanLimitStatus of the last rate-limit event
    char status_type[32];       // its window ("five_hour", "seven_day", ...)
    u64 ctx_used, ctx_size;     // context of the account's last harness turn (tokens); size 0 = unknown
    u64 ctx_ms;
    f64 session_cost_usd;       // cumulative cost the agent reported for that session (< 0 unknown)
    bool unavailable;           // the backend reports no plan usage (note says why)
    char note[160];             // last refresh error / why nothing is available ("" none)
    u64 refresh_ms;             // last /usage refresh that finished (ok or not)
    bool refreshing;            // a /usage refresh is running
};

// A rate-limit event in neutral form (from AcpRateLimit).
struct PlanRateEvent {
    u8 status;                  // PlanLimitStatus
    char type[32];              // "five_hour", "seven_day", "seven_day_opus", "seven_day_sonnet", "overage", ...
    f64 utilization;            // fraction 0..1 or percent; < 0 = not sent
    u64 resets_ms;              // 0 = not sent
};

// ---- store (thread-safe) ----
void plan_usage_note_rate(u32 account, const PlanRateEvent* e, u64 now_ms);
// Context reading / session cost of a harness turn (size 0 / cost < 0 keep the previous value).
void plan_usage_note_context(u32 account, u64 used, u64 size, f64 cost_usd, u64 now_ms);
// Replaces the windows / plan / extra line with a parsed /usage result.
void plan_usage_set_windows(u32 account, const PlanUsage* parsed, u64 now_ms);
// Refresh bookkeeping: running flag, finish time + note ("" = ok).
void plan_usage_set_refreshing(u32 account, bool running, u64 now_ms);
// Claims a refresh: false when one runs or the last finished less than `min_age_ms` ago; else marks it running.
bool plan_usage_begin_refresh(u32 account, u32 min_age_ms, u64 now_ms);
void plan_usage_set_note(u32 account, const char* note, bool unavailable, u64 now_ms);
// False (out zeroed, session_cost_usd -1) when nothing is known for the account.
bool plan_usage_get(u32 account, PlanUsage* out);
void plan_usage_forget(u32 account);
void plan_usage_clear();        // tests

// ---- pure helpers ----
// Utilization as sent → percent 0..100 (values ≤ 1 are fractions); < 0 stays unknown.
f32 plan_pct(f64 utilization);
// Window kind for an SDK rateLimitType ("five_hour" → PW_SESSION ...); `label` gets a display label.
u8 plan_kind_of_type(const char* type, char* label, u32 cap);
// Folds a rate-limit event into `p` (its window's % / reset when sent; status).
void plan_apply_rate(PlanUsage* p, const PlanRateEvent* e, u64 now_ms);
// Parses the text of the agent's `/usage` answer: claude-agent-acp's markdown ("**5-hour limit** — **42%** ·
// Resets Dec 4, 2:30 PM PST") or Claude Code's own plain output ("Current session … 42% used · Resets 2:30pm").
// Reset times without a year / date are read as local time in the next 12 months / 24 hours from now_ms.
// False when no window was found (out still gets the plan line when present).
bool plan_parse_usage_text(const char* text, u32 len, u64 now_ms, PlanUsage* out);
// The first window of a kind, or null.
const PlanWindow* plan_window(const PlanUsage* p, u8 kind);
// The window closest to its limit (highest %), or null when none has a %.
const PlanWindow* plan_window_max(const PlanUsage* p);
