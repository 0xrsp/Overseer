// ade settings tools: settings_get (settings, accounts, models), settings_set (a safe subset of the settings).
// Never reachable from here: permission rules, MCP servers, the agent shell, accounts and their secrets, the app
// preamble — the user changes those in Settings.
#include "acct/plan_usage.h"
#include "acct/usage.h"
#include "agent/ratelimit.h"
#include "app/ade_mcp_internal.h"
#include "app/model_catalog.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/tool_status.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "llm/models.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void settings_get(void*, const JsonDoc*, u32, McpToolResult*);
static void settings_set(void*, const JsonDoc*, u32, McpToolResult*);

static const McpToolDef TOOLS[] = {
    { "settings_get",
      "The app's version and settings (theme, zoom, font size, window, worktrees, peregrine, defaults for new chats, default model "
      "per provider), its accounts (id, label, kind; never secrets), with `usage` each account's tokens / cost, plan "
      "windows and rate limits, and with `account` that account's models with their effort levels and its usage.",
      "{\"type\":\"object\",\"properties\":{\"account\":{\"type\":\"string\",\"description\":\"Account id or label: its models and usage\"},"
      "\"usage\":{\"type\":\"boolean\",\"description\":\"Per account: tokens / cost today and in the last 30 days, plan usage "
      "windows (harness accounts), API rate limits\"},"
      "\"tools\":{\"type\":\"boolean\",\"description\":\"Versions of the bundled tools and agents, as last checked in Help\"},"
      "\"instructions\":{\"type\":\"boolean\",\"description\":\"Include the global saved instructions text\"}},"
      "\"additionalProperties\":false}",
      settings_get, MCP_TOOL_READONLY },
    { "settings_set",
      "Change app settings. Only the given keys change. default_mode above yours, global_instructions (sent to every "
      "chat), turning a read_*_md on and turning worktrees off need full mode. Permission rules, MCP servers, accounts "
      "and the agent shell are the user's to change in Settings.",
      "{\"type\":\"object\",\"properties\":{"
      "\"theme\":{\"type\":\"string\",\"enum\":[\"system\",\"light\",\"dark\"]},"
      "\"ui_zoom\":{\"type\":\"number\",\"minimum\":0.5,\"maximum\":3},"
      "\"font_size\":{\"type\":\"number\",\"minimum\":10,\"maximum\":24},"
      "\"close_to_tray\":{\"type\":\"boolean\",\"description\":\"The window's close button hides the app in the notification area\"},"
      "\"worktrees\":{\"type\":\"boolean\",\"description\":\"In git projects agents make code changes in a worktree of their own "
      "(projects can opt out)\"},"
      "\"peregrine\":{\"type\":\"boolean\",\"description\":\"Enable the built-in Peregrine reverse-engineering MCP server (adds ~700 tokens per request)\"},"
      "\"default_account\":{\"type\":\"string\",\"description\":\"Account id or label for new chats\"},"
      "\"default_mode\":{\"type\":\"string\",\"enum\":[\"plan\",\"ask\",\"auto-edit\",\"full\"]},"
      "\"read_agents_md\":{\"type\":\"boolean\"},\"read_claude_md\":{\"type\":\"boolean\"},\"read_gemini_md\":{\"type\":\"boolean\"},"
      "\"model_defaults\":{\"type\":\"object\",\"description\":\"Per provider / harness (Anthropic, OpenAI, Google, ClaudeCode, Codex, "
      "Antigravity): {\\\"model\\\": id (\\\"\\\" = first offered), \\\"effort\\\": level}\","
      "\"additionalProperties\":{\"type\":\"object\",\"properties\":{\"model\":{\"type\":\"string\"},\"effort\":{\"type\":\"string\"}},\"additionalProperties\":false}},"
      "\"global_instructions\":{\"type\":\"string\",\"maxLength\":100000}},"
      "\"additionalProperties\":false}",
      settings_set, 0 },
};

ADE_MCP_TOOLS(settings, TOOLS, 0, nullptr)

// ---- settings_get -----------------------------------------------------------------------------------------

// "0.4.0": the VERSIONINFO resource of this module (src/app/gui.rc). VS_VERSIONINFO starts with three WORDs and
// L"VS_VERSION_INFO" (padded to 40 bytes), then VS_FIXEDFILEINFO: signature, struct version, file MS / LS, product
// MS / LS.
static void app_version(char* out, u32 cap) {
    str_copy(out, cap, "unknown");
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)(void*)&app_version, &m))
        return;
    HRSRC rs = FindResourceW(m, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16));     // RT_VERSION
    HGLOBAL g = rs ? LoadResource(m, rs) : nullptr;
    const u8* d = g ? (const u8*)LockResource(g) : nullptr;
    u32 v[6];
    if (!d || SizeofResource(m, rs) < 40 + sizeof(v)) return;
    memcpy(v, d + 40, sizeof(v));
    if (v[0] != 0xFEEF04BDu) return;
    snprintf(out, cap, "%u.%u.%u", v[4] >> 16, v[4] & 0xFFFF, v[5] >> 16);
}

// Local date (yyyymmdd) `days` before today, as usage.h keys its rows.
static u32 day_before(u32 days) {
    const time_t t = time(nullptr) - (time_t)days * 86400;
    struct tm lt;
    if (localtime_s(&lt, &t)) return 0;
    return (u32)(lt.tm_year + 1900) * 10000 + (u32)(lt.tm_mon + 1) * 100 + (u32)lt.tm_mday;
}

static void usage_part(AdeReq* r, const char* label, const UsageRow* u) {
    char tok[32], cost[32];
    ui_fmt_tokens(u->input + u->output + u->cache_read + u->cache_write, tok, sizeof(tok));     // as the Accounts window
    ui_fmt_cost(u->cost_micro_usd, cost, sizeof(cost));
    ade_printf(r, "%s %u request%s, %s tokens, %s", label, u->requests, u->requests == 1 ? "" : "s", tok, cost);
}

// Usage lines of one account: tokens / cost (usage.h), the plan's windows (harness accounts, plan_usage.h) and the
// rate limits of the last API response (ratelimit.h), each where known.
static void account_usage(AdeReq* r, const Account* a) {
    const u32 today = usage_today();
    const UsageRow d = usage_sum(a->id, today, today), m = usage_sum(a->id, day_before(29), today);
    ade_printf(r, "  usage: ");
    usage_part(r, "today", &d);
    usage_part(r, "; last 30 days", &m);
    ade_printf(r, "\n");
    char when[48];
    PlanUsage p;
    if (a->kind == ACCT_HARNESS && plan_usage_get(a->id, &p)) {
        ade_printf(r, "  plan%s%s", p.plan[0] ? " " : "", p.plan);
        if (p.windows_ms) {
            ade_ms_text(p.windows_ms, when, sizeof(when));
            ade_printf(r, " (as of %s)", when);
        }
        ade_printf(r, ":");
        u32 shown = 0;
        for (u32 i = 0; i < p.win_count && i < PLAN_WIN_MAX; ++i) {
            const PlanWindow* w = &p.win[i];
            if (w->pct < 0) continue;
            ade_printf(r, "%s %s window %.0f%% used", shown++ ? ";" : "", w->label, w->pct);
            if (w->resets_ms) ade_ms_text(w->resets_ms, when, sizeof(when));
            else str_copy(when, sizeof(when), w->resets_text);
            if (when[0]) ade_printf(r, ", resets %s", when);
        }
        if (!shown) ade_printf(r, " no windows known yet (the Accounts window refreshes them)");
        if (p.status == PLS_REJECTED) ade_printf(r, "; the last turn hit a plan limit");
        else if (p.status == PLS_WARNING) ade_printf(r, "; the last turn was close to a plan limit");
        if (p.extra[0]) ade_printf(r, "; %s", p.extra);
        ade_printf(r, "\n");
        if (p.note[0]) ade_printf(r, "  plan note: %s\n", p.note);
    }
    RateLimits rl;
    if (ratelimit_get(a->id, &rl) && rl.time_ms) {
        char text[320];
        ratelimit_describe(&rl, tr_now_ms(), text, sizeof(text));
        ade_ms_text(rl.time_ms, when, sizeof(when));
        if (text[0]) ade_printf(r, "  rate limits (last response, %s): %s\n", when, text);
    }
}

// Help → Bundled tools and agents: versions found when that window (or Setup) last checked; never probes from here.
static void tools_list(AdeReq* r) {
    ade_printf(r, "tools:");
    u32 known = 0;
    for (u32 i = 0; i < tool_status_count(); ++i) {
        ToolInfo t;
        tool_status_get(i, &t);
        if (t.state == TS_UNCHECKED) continue;
        ade_printf(r, "%s %s ", known++ ? ";" : "", t.name);
        if (t.state == TS_MISSING) ade_printf(r, "not found");
        else ade_printf(r, "%s%s", t.version[0] ? t.version : t.version_pending ? "(checking)" : "(version unknown)",
                        t.state == TS_BUNDLED ? " (bundled)" : "");
    }
    ade_printf(r, "%s\n", known ? "" : " not checked in this run (Help \xE2\x86\x92 Bundled tools and agents checks them)");
}

static void get_ui(AdeReq* r) {
    const Account* only = nullptr;
    if (ade_str(r, "account")[0] && !(only = ade_find_account(r, ade_str(r, "account")))) return;
    if (only) {
        CatalogEntry e[64];
        const u32 n = catalog_models(only->id, e, 64);
        ade_printf(r, "Models of account %u \"%s\"%s:\n", only->id, only->label, n ? "" : " (none known yet: the list loads in the background)");
        if (!n) catalog_refresh(only->id);
        for (u32 i = 0; i < n; ++i) {
            const ModelCaps* m = e[i].caps;
            if (!m || !m->id) continue;
            ade_printf(r, "- %s", m->id);
            if (m->name && strcmp(m->name, m->id)) ade_printf(r, " \"%s\"", m->name);
            if (m->context) ade_printf(r, " context %u", m->context);
            if (m->effort_mask) {
                ade_printf(r, " efforts");
                for (u8 k = 0; k < EFF_COUNT; ++k)
                    if (m->effort_mask & (1u << k)) ade_printf(r, " %s", effort_id(k));
            }
            ade_printf(r, "\n");
        }
        account_usage(r, only);
        return;
    }
    const Config* g = &g_config;
    const Account* da = acct_find((const AcctTable*)&g_accounts, g->default_account);
    char version[32];
    app_version(version, sizeof(version));
    ade_printf(r, "version: %s\ntheme: %s\nui_zoom: %.2f\nfont_size: %.1f\nclose_to_tray: %s\nworktrees: %s\nperegrine: %s\ndefault_account: %s\n"
                  "default_mode: %s\nread_agents_md: %s\nread_claude_md: %s\nread_gemini_md: %s\nmodel_defaults:\n",
               version, g->theme, g->ui_zoom, g->font_size, g->close_to_tray ? "true" : "false", g->worktrees ? "true" : "false",
               g->peregrine ? "true" : "false", da ? da->label : "(none)", g->default_mode,
               g->read_agents_md ? "true" : "false", g->read_claude_md ? "true" : "false", g->read_gemini_md ? "true" : "false");
    for (u8 s = 0; s < MSLOT_COUNT; ++s)
        ade_printf(r, "  %s: %s / %s\n", config_slot_key(s), g->model_defaults[s].model[0] ? g->model_defaults[s].model : "(first offered)",
                   effort_id(g->model_defaults[s].effort));
    u32 len = 0;
    char* instr = config_instructions_load(&len);
    if (ade_bool(r, "instructions", false)) {
        ade_printf(r, "global_instructions:\n");
        ade_append(r, instr ? instr : "", instr ? len : 0);
        ade_printf(r, "\n");
    } else {
        ade_printf(r, "global_instructions: %u characters\n", instr ? len : 0);
    }
    free(instr);
    const bool usage = ade_bool(r, "usage", false);
    ade_printf(r, "accounts (id, label, kind, default model):\n");
    for (u32 i = 0; i < g_accounts.rows.count; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        char model[96];
        u8 effort;
        state_account_defaults(a, model, sizeof(model), &effort);
        const char* what = a->kind == ACCT_HARNESS ? harness_id(a->harness) : provider_id(a->provider);
        ade_printf(r, "- %u \"%s\" %s %s / %s / %s%s\n", a->id, a->label, acct_kind_id(a->kind), what, model[0] ? model : "(model unknown)",
                   effort_id(effort), (a->flags & AF_DISABLED) ? " (disabled)" : "");
        if (usage) account_usage(r, a);
    }
    if (ade_bool(r, "tools", false)) tools_list(r);
}

static void settings_get(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, get_ui);
    ade_finish(&r, out);
}

// ---- settings_set -----------------------------------------------------------------------------------------

static bool num(const AdeReq* r, const char* key, f64* out) {
    const JsonNode* n = json_node(r->a, json_get(r->a, r->o, key));
    if (!n || n->kind != JSON_NUMBER || n->num != n->num) return false;
    *out = n->num;
    return true;
}

static void set_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    // Validate everything first; apply only when all of it is allowed.
    const char* theme = ade_str(r, "theme");
    if (ade_has(r, "theme")) {
        bool ok = false;
        for (u32 i = 0; i < theme_count() && !ok; ++i) ok = !strcmp(theme_id(i), theme);
        if (!ok) {
            ade_errorf(r, "Unknown theme \"%s\" (system, light, dark).", theme);
            return;
        }
    }
    f64 zoom = 0, font = 0;
    if (ade_has(r, "ui_zoom") && (!num(r, "ui_zoom", &zoom) || zoom < CONFIG_UI_ZOOM_MIN || zoom > CONFIG_UI_ZOOM_MAX)) {
        ade_errorf(r, "ui_zoom must be a number from %.1f to %.1f.", CONFIG_UI_ZOOM_MIN, CONFIG_UI_ZOOM_MAX);
        return;
    }
    if (ade_has(r, "font_size") && (!num(r, "font_size", &font) || font < 10.0 || font > 24.0)) {
        ade_errorf(r, "font_size must be a number from 10 to 24.");
        return;
    }
    const Account* acct = nullptr;
    if (ade_has(r, "default_account") && !(acct = ade_find_account(r, ade_str(r, "default_account")))) return;
    u8 mode = 0;
    if (ade_has(r, "default_mode")) {
        if (!perm_mode_parse(ade_str(r, "default_mode"), &mode)) {
            ade_errorf(r, "Unknown mode \"%s\".", ade_str(r, "default_mode"));
            return;
        }
        // The global default reaches every project: what the caller may give where it has no folders.
        DelegateScope any = {};
        any.mode = mode;
        char why[256];
        if (!delegate_allowed(&c.scope.d, &any, why, sizeof(why))) {
            ade_errorf(r, "Not allowed: %s (the default applies to every project). Ask the user.", why);
            return;
        }
    }
    const u32 md = json_get(r->a, r->o, "model_defaults");
    ModelDefault slots[MSLOT_COUNT];
    bool slot_set[MSLOT_COUNT] = {};
    memcpy(slots, g_config.model_defaults, sizeof(slots));
    if (json_kind(r->a, md) == JSON_OBJECT) {
        for (u32 k = json_node(r->a, md)->first; k != JSON_NONE; k = json_node(r->a, k)->next) {
            u8 slot = MSLOT_COUNT;
            for (u8 s = 0; s < MSLOT_COUNT; ++s)
                if (str_ieq(config_slot_key(s), json_key(r->a, k))) slot = s;
            if (slot == MSLOT_COUNT) {
                ade_errorf(r, "Unknown model_defaults key \"%s\" (Anthropic, OpenAI, Google, ClaudeCode, Codex, Antigravity).", json_key(r->a, k));
                return;
            }
            const u32 m = json_get(r->a, k, "model"), e = json_get(r->a, k, "effort");
            if (json_kind(r->a, m) == JSON_STRING) str_copy(slots[slot].model, sizeof(slots[slot].model), json_str(r->a, m));
            if (json_kind(r->a, e) == JSON_STRING) {
                const u8 eff = effort_from_id(json_str(r->a, e));
                if (eff == EFF_DEFAULT) {
                    ade_errorf(r, "model_defaults.%s.effort must be a level (none, minimal, low, medium, high, xhigh, max).", json_key(r->a, k));
                    return;
                }
                slots[slot].effort = eff;
            }
            slot_set[slot] = true;
        }
    }
    // Turning an instruction file on puts every repository's copy of it into every chat's prompt, like global
    // instructions: full mode only (turning one off is always fine).
    static const char* const MD[] = { "read_agents_md", "read_claude_md", "read_gemini_md" };
    bool* const mdv[] = { &g_config.read_agents_md, &g_config.read_claude_md, &g_config.read_gemini_md };
    for (u32 i = 0; i < 3; ++i)
        if (ade_has(r, MD[i]) && ade_bool(r, MD[i], *mdv[i]) && !*mdv[i] && c.scope.d.mode != PERM_FULL) {
            ade_errorf(r, "Not allowed: %s adds repository files to every chat's instructions; turning it on needs full mode. Ask the user.", MD[i]);
            return;
        }
    // Without worktrees agents edit the user's checkouts directly, in every git project: turning them off needs full mode.
    if (ade_has(r, "worktrees") && !ade_bool(r, "worktrees", g_config.worktrees) && g_config.worktrees && c.scope.d.mode != PERM_FULL) {
        ade_errorf(r, "Not allowed: with worktrees off agents edit the user's checkouts directly; turning them off needs full mode. Ask the user.");
        return;
    }
    const bool instr = ade_has(r, "global_instructions");
    if (instr) {
        if (c.scope.d.mode != PERM_FULL) {
            ade_errorf(r, "Not allowed: global instructions go to every chat, including ones in full mode; that needs full mode. Ask the user.");
            return;
        }
        if (settings_instructions_dirty()) {
            ade_errorf(r, "The user is editing the instructions in Settings right now; ask them.");
            return;
        }
    }
    // Apply.
    if (ade_has(r, "theme")) {
        str_copy(g_config.theme, sizeof(g_config.theme), theme);
        theme_set(theme);
        ade_printf(r, "theme: %s\n", theme);
    }
    if (ade_has(r, "ui_zoom")) {
        g_config.ui_zoom = (f32)zoom;
        ade_printf(r, "ui_zoom: %.2f\n", zoom);
    }
    if (ade_has(r, "font_size")) {
        g_config.font_size = floorf((f32)font * 2.0f + 0.5f) * 0.5f;
        ade_printf(r, "font_size: %.1f\n", g_config.font_size);
    }
    if (ade_has(r, "close_to_tray")) {      // read when the window closes (quit.cpp): nothing else to update
        g_config.close_to_tray = ade_bool(r, "close_to_tray", g_config.close_to_tray);
        ade_printf(r, "close_to_tray: %s\n", g_config.close_to_tray ? "true" : "false");
    }
    if (ade_has(r, "worktrees")) {
        g_config.worktrees = ade_bool(r, "worktrees", g_config.worktrees);
        ade_printf(r, "worktrees: %s (new turns follow it)\n", g_config.worktrees ? "true" : "false");
    }
    if (ade_has(r, "peregrine")) {
        g_config.peregrine = ade_bool(r, "peregrine", g_config.peregrine);
        peregrine_mcp_sync();
        ade_printf(r, "peregrine: %s\n", g_config.peregrine ? "true" : "false");
    }
    if (acct) {
        g_config.default_account = acct->id;
        ade_printf(r, "default_account: %s\n", acct->label);
    }
    if (ade_has(r, "default_mode")) {
        str_copy(g_config.default_mode, sizeof(g_config.default_mode), perm_mode_name(mode));
        ade_printf(r, "default_mode: %s\n", g_config.default_mode);
    }
    for (u32 i = 0; i < 3; ++i)
        if (ade_has(r, MD[i])) {
            *mdv[i] = ade_bool(r, MD[i], *mdv[i]);
            ade_printf(r, "%s: %s\n", MD[i], *mdv[i] ? "true" : "false");
        }
    for (u8 s = 0; s < MSLOT_COUNT; ++s)
        if (slot_set[s]) {
            g_config.model_defaults[s] = slots[s];
            ade_printf(r, "model_defaults.%s: %s / %s\n", config_slot_key(s), slots[s].model[0] ? slots[s].model : "(first offered)",
                       effort_id(slots[s].effort));
        }
    if (instr) {
        const char* t = ade_str(r, "global_instructions");
        if (config_instructions_save(t, (u32)strlen(t))) {
            settings_reset_instructions();      // the Settings page reloads it
            ade_printf(r, "global_instructions: %u characters (new turns get them)\n", (u32)strlen(t));
        } else {
            ade_printf(r, "global_instructions: not saved (scripted run or the file can't be written)\n");
        }
    }
    if (r->text.count) state_config_changed();
    else ade_printf(r, "Nothing to change.");
}

static void settings_set(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, set_ui);
    ade_finish(&r, out);
}
