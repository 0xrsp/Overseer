// Usage / effort texts (text/usage_fmt.h).
#include "text/usage_fmt.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

namespace {

const char* const DOT = " \xC2\xB7 ";

// Appends `piece` with a " · " separator.
void add(char* out, u32 cap, const char* piece) {
    if (!piece || !*piece) return;
    if (out[0]) str_append(out, cap, DOT);
    str_append(out, cap, piece);
}

u32 pct_round(f32 p) { return p <= 0 ? 0u : p >= 100 ? 100u : (u32)(p + 0.5f); }

}  // namespace

void ufmt_tokens(u64 n, char* out, u32 cap) {
    if (n < 1000) snprintf(out, cap, "%llu", (unsigned long long)n);
    else if (n < 100000) snprintf(out, cap, "%.1fk", n / 1000.0);
    else if (n < 1000000) snprintf(out, cap, "%lluk", (unsigned long long)(n / 1000));
    else snprintf(out, cap, "%.1fM", n / 1000000.0);
}

void ufmt_cost(u64 micro, char* out, u32 cap) {
    if (!micro) out[0] = 0;
    else if (micro < 10000) snprintf(out, cap, "<$0.01");
    else if (micro < 1000000000ull) snprintf(out, cap, "$%.2f", micro / 1e6);
    else snprintf(out, cap, "$%.0f", micro / 1e6);
}

void ufmt_reset(u64 resets_ms, u64 now_ms, char* out, u32 cap) {
    out[0] = 0;
    if (!resets_ms) return;
    const time_t t = (time_t)(resets_ms / 1000);
    struct tm lt;
    if (localtime_s(&lt, &t)) return;
    const u64 ahead = resets_ms > now_ms ? resets_ms - now_ms : 0;
    if (ahead < 24ull * 3600 * 1000) strftime(out, cap, "%H:%M", &lt);
    else if (ahead < 6ull * 24 * 3600 * 1000) strftime(out, cap, "%a %H:%M", &lt);
    else strftime(out, cap, "%d %b", &lt);
    if (out[0] == '0' && out[1] >= '1' && out[1] <= '9' && out[2] == ' ') memmove(out, out + 1, strlen(out));     // "05 Dec" → "5 Dec"
}

void ufmt_window_tag(const PlanWindow* w, char* out, u32 cap) {
    switch (w->kind) {
        case PW_SESSION: str_copy(out, cap, "5h"); return;
        case PW_WEEK: str_copy(out, cap, "week"); return;
        case PW_OVERAGE: str_copy(out, cap, "extra"); return;
        case PW_WEEK_MODEL: {
            const char* dot = strstr(w->label, "\xC2\xB7");
            const char* name = dot ? dot + 2 : w->label;
            while (*name == ' ') ++name;
            str_copy(out, cap, name);
            return;
        }
        default: str_copy(out, cap, w->label); return;
    }
}

void ufmt_plan_short(const PlanUsage* p, u64 now_ms, char* out, u32 cap) {
    out[0] = 0;
    if (!p) return;
    if (p->status == PLS_REJECTED) add(out, cap, "limit reached");
    const PlanWindow* five = plan_window(p, PW_SESSION);
    const PlanWindow* week = plan_window(p, PW_WEEK);
    char piece[64], tag[40];
    const PlanWindow* main_windows[2] = { five, week };
    for (const PlanWindow* w : main_windows) {
        if (!w || w->pct < 0) continue;
        ufmt_window_tag(w, tag, sizeof(tag));
        snprintf(piece, sizeof(piece), "%s %u%%", tag, pct_round(w->pct));
        add(out, cap, piece);
    }
    // A model's weekly window only when it is the tighter one.
    const PlanWindow* top = plan_window_max(p);
    if (top && top != five && top != week && top->pct >= 0 && (!week || top->pct > week->pct)) {
        ufmt_window_tag(top, tag, sizeof(tag));
        snprintf(piece, sizeof(piece), "%s %u%%", tag, pct_round(top->pct));
        add(out, cap, piece);
    }
    const PlanWindow* r = five && (five->resets_ms || five->resets_text[0]) ? five : top;
    if (r && (r->resets_ms || r->resets_text[0])) {
        char when[48];
        if (r->resets_ms) ufmt_reset(r->resets_ms, now_ms, when, sizeof(when));
        else str_copy(when, sizeof(when), r->resets_text);
        snprintf(piece, sizeof(piece), "resets %s", when);
        add(out, cap, piece);
    }
}

void ufmt_api_short(u64 tokens, u64 cost_micro, char* out, u32 cap) {
    out[0] = 0;
    if (!tokens && !cost_micro) return;
    char tok[32], cost[32], piece[64];
    ufmt_tokens(tokens, tok, sizeof(tok));
    snprintf(piece, sizeof(piece), "today %s tok", tok);
    add(out, cap, piece);
    ufmt_cost(cost_micro, cost, sizeof(cost));
    add(out, cap, cost);
}

void ufmt_effort_default(const char* vendor, const char* agent_level, const char* model_default, char* out, u32 cap) {
    if (vendor && *vendor) {
        const bool concrete = agent_level && *agent_level && strcmp(agent_level, "Default") && strcmp(agent_level, "default") &&
                              strcmp(agent_level, "Auto") && strcmp(agent_level, "auto");
        if (concrete) snprintf(out, cap, "Default (%s: %s)", vendor, agent_level);
        else snprintf(out, cap, "Default (%s decides)", vendor);
        return;
    }
    snprintf(out, cap, "Default (%s)", model_default && *model_default ? model_default : "model default");
}

void ufmt_time(u64 time_ms, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    if (!time_ms) return;
    const time_t t = (time_t)(time_ms / 1000);
    struct tm lt;
    if (localtime_s(&lt, &t)) return;
    strftime(out, cap, "%H:%M", &lt);
}

void ufmt_footer(const FooterIn* in, char* out, u32 cap) {
    out[0] = 0;
    if (!cap) return;
    add(out, cap, in->model);
    if (in->effort < EFF_COUNT) add(out, cap, effort_id(in->effort));
    const Usage& u = in->usage;
    if (u.input || u.output || u.cache_read || u.cache_write) {
        char a[16], b[16], piece[48];
        ufmt_tokens(u.input + u.cache_read + u.cache_write, a, sizeof(a));
        ufmt_tokens(u.output, b, sizeof(b));
        snprintf(piece, sizeof(piece), "%s in / %s out", a, b);
        add(out, cap, piece);
    }
    char cost[32];
    ufmt_cost(in->cost_micro, cost, sizeof(cost));
    add(out, cap, cost);
    char hm[16];
    ufmt_time(in->time_ms, hm, sizeof(hm));
    add(out, cap, hm);
}

void ufmt_status(const StatusIn* in, char* out, u32 cap) {
    out[0] = 0;
    if (!cap) return;
    char piece[96];
    if (in->ctx_size) {
        const f64 p = (f64)in->ctx_used * 100.0 / (f64)in->ctx_size;
        snprintf(piece, sizeof(piece), "ctx %u%%", p >= 100.0 ? 100u : (u32)(p + 0.5));
        add(out, cap, piece);
    }
    bool plan = false;
    if (in->plan) {
        ufmt_plan_short(in->plan, in->now_ms, piece, sizeof(piece));
        // Drop the reset time here (tooltip): the line stays short.
        if (char* r = strstr(piece, " \xC2\xB7 resets ")) *r = 0;
        else if (!strncmp(piece, "resets ", 7)) piece[0] = 0;
        plan = piece[0] != 0;
        add(out, cap, piece);
    }
    if (!plan && in->req_limit > 0 && in->req_remaining >= 0) {
        snprintf(piece, sizeof(piece), "%lld/%lld req", (long long)in->req_remaining, (long long)in->req_limit);
        add(out, cap, piece);
    } else if (!plan && in->tok_limit > 0 && in->tok_remaining >= 0) {
        char a[16], b[16];
        ufmt_tokens((u64)in->tok_remaining, a, sizeof(a));
        ufmt_tokens((u64)in->tok_limit, b, sizeof(b));
        snprintf(piece, sizeof(piece), "%s/%s tok", a, b);
        add(out, cap, piece);
    }
    if (!plan && (in->session_in || in->session_out)) {
        char a[16], b[16];
        ufmt_tokens(in->session_in, a, sizeof(a));
        ufmt_tokens(in->session_out, b, sizeof(b));
        snprintf(piece, sizeof(piece), "%s in / %s out", a, b);
        add(out, cap, piece);
    }
    char cost[32];
    ufmt_cost(in->session_cost_micro, cost, sizeof(cost));
    add(out, cap, cost);
}
