// Usage / effort helpers for the session UI (app/session_ui.h): effort levels per account, model display names,
// account usage texts, plan-usage refreshes of harness accounts.
#include "acct/plan_usage.h"
#include "acct/usage.h"
#include "agent/harness.h"
#include "app/app.h"
#include "app/model_catalog.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "core/str.h"
#include "project/paths.h"
#include "text/usage_fmt.h"
#include <string.h>

const ModelCaps* sessui_effort_caps(const Account* a, const char* model, ModelCaps* scratch) {
    if (a && a->kind == ACCT_HARNESS) {        // the agent's thought levels ride on its catalog rows
        CatalogEntry e[CATALOG_MAX];
        const u32 n = catalog_models(a->id, e, CATALOG_MAX);
        const ModelCaps* first = nullptr;
        for (u32 i = 0; i < n; ++i) {
            if (!e[i].caps || !e[i].caps->id) continue;
            if (!first) first = e[i].caps;
            if (model && model[0] && !strcmp(e[i].caps->id, model)) return e[i].caps;
        }
        if (first) return first;
        memset(scratch, 0, sizeof(*scratch));
        scratch->id = model ? model : "";
        scratch->name = scratch->id;
        scratch->provider = PROV_HARNESS;
        scratch->effort_default = EFF_DEFAULT;
        return scratch;
    }
    return model_caps(a ? a->provider : PROV_NONE, model ? model : "", scratch);
}

const char* sessui_model_name(u8 provider, u32 account, const char* id) {
    static char s_name[128];
    if (!id || !id[0]) return "";
    if (provider == PROV_HARNESS) {
        CatalogEntry e[CATALOG_MAX];
        const u32 n = account ? catalog_models(account, e, CATALOG_MAX) : 0;
        for (u32 i = 0; i < n; ++i)
            if (e[i].caps && e[i].caps->id && !strcmp(e[i].caps->id, id) && e[i].caps->name && e[i].caps->name[0]) {
                str_copy(s_name, sizeof(s_name), e[i].caps->name);
                return s_name;
            }
        return id;
    }
    const ModelCaps* m = model_find(provider, id);
    return m && m->name && m->name[0] ? m->name : id;
}

void sessui_account_usage(const Account* a, char* out, u32 cap) {
    out[0] = 0;
    if (!a) return;
    const u64 now = tr_now_ms();
    if (a->kind == ACCT_HARNESS) {
        PlanUsage p;
        if (!plan_usage_get(a->id, &p)) return;
        ufmt_plan_short(&p, now, out, cap);
        if (!out[0] && p.unavailable) str_copy(out, cap, "usage not reported");
        return;
    }
    const u32 today = usage_today();
    const UsageRow u = usage_sum(a->id, today, today);
    ufmt_api_short(u.input + u.output + u.cache_read + u.cache_write, u.cost_micro_usd, out, cap);
}

static void refreshed() { app_wake(); }

void sessui_usage_refresh(const Account* a, u32 max_age_ms, bool forced) {
    if (!a || a->kind != ACCT_HARNESS) return;
    // Scripted runs never start a real agent (Codex / Antigravity only get their "not reported" note: no process).
    if (!forced && a->harness == HARNESS_CLAUDE && (paths_ini_none() || demo_env("ADE_DEMO_PLAN"))) return;
    harness_usage_refresh(a, forced ? 0 : max_age_ms, refreshed);
}

void sessui_usage_demo() {
    static bool s_done;
    if (s_done || !demo_env("ADE_DEMO_PLAN")) return;
    s_done = true;
    const u64 now = tr_now_ms();
    for (u32 i = 0; i < g_accounts.rows.count; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        if (a->kind != ACCT_HARNESS) continue;
        if (a->harness != HARNESS_CLAUDE) {
            plan_usage_set_note(a->id, "Codex doesn't report plan usage to other apps.", true, now);
            continue;
        }
        PlanUsage p = {};
        str_copy(p.plan, sizeof(p.plan), "Max");
        const struct { u8 kind; const char* label; f32 pct; u64 in_ms; } W[] = {
            { PW_SESSION, "5-hour", 42.0f, 2ull * 3600 * 1000 + 17 * 60 * 1000 },
            { PW_WEEK, "Weekly", 18.0f, 4ull * 24 * 3600 * 1000 },
            { PW_WEEK_MODEL, "Weekly \xC2\xB7 Opus", 23.0f, 4ull * 24 * 3600 * 1000 },
        };
        for (const auto& w : W) {
            PlanWindow* x = &p.win[p.win_count++];
            x->kind = w.kind;
            str_copy(x->label, sizeof(x->label), w.label);
            x->pct = w.pct;
            x->resets_ms = now + w.in_ms;
        }
        plan_usage_set_windows(a->id, &p, now);
        plan_usage_note_context(a->id, 76000, 200000, 0.18, now);
        PlanRateEvent e = {};
        e.status = PLS_ALLOWED;
        str_copy(e.type, sizeof(e.type), "five_hour");
        e.utilization = -1.0;
        plan_usage_note_rate(a->id, &e, now);
        plan_usage_set_refreshing(a->id, false, now - 3 * 60 * 1000);
    }
}
