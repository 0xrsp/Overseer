#pragma once
// Token / cost counters per account per local day, persisted in usage.ini (data dir). One process-wide table behind
// a lock: usage_add may be called from agent workers; everything else is for the UI thread.
//
// usage.ini: [Usage] lines `<account>/<yyyymmdd>=<requests> <input> <output> <cache_read> <cache_write> <reasoning>
// <cost_micro_usd>`; malformed lines are skipped.
#include "core/vec.h"
#include "llm/transcript.h"

struct UsageRow {
    u32 account;
    u32 day;                // local date as yyyymmdd
    u32 requests;
    u64 input, output, cache_read, cache_write, reasoning;
    u64 cost_micro_usd;
};

u32 usage_today();
// Adds one response's usage (day 0 = today). Thread-safe.
void usage_add(u32 account, const Usage* u, u64 cost_micro_usd, u32 day = 0);
// Sum over account (0 = all accounts) and the inclusive day range [day_from, day_to] (0 / 0 = all days).
UsageRow usage_sum(u32 account, u32 day_from, u32 day_to);
// Copy of every row (sorted by day, then account) for history views.
void usage_rows(Vec<UsageRow>* out);
void usage_clear();
// usage.ini in the data dir (path8 = null) or the given file. Load replaces the table; save writes only when
// something changed since the last load / save.
bool usage_load(const char* path8 = nullptr);
bool usage_save(const char* path8 = nullptr);
