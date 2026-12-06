// Plan usage (acct/plan_usage.h): the `/usage` answer parser (fixture from the real claude-agent-acp 0.114.0 output,
// personal parts replaced), rate-limit events, the per-account store; usage texts (text/usage_fmt.h).
#include "acct/plan_usage.h"
#include "zc/str.h"
#include "test.h"
#include "text/usage_fmt.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {

// Local time → unix ms.
u64 local_ms(int year, int mon, int day, int hour, int min) {
    struct tm t = {};
    t.tm_year = year - 1900;
    t.tm_mon = mon - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = min;
    t.tm_isdst = -1;
    return (u64)mktime(&t) * 1000;
}

bool parse(const char* text, u64 now, PlanUsage* p) {
    memset(p, 0, sizeof(*p));
    return plan_parse_usage_text(text, (u32)strlen(text), now, p);
}

}  // namespace

TEST(test_plan_parse_real, "plan usage: /usage markdown of claude-agent-acp (real output) → windows, plan, resets") {
    char path[1024];
    u32 len = 0;
    char* text = test_read_file(test_data_path("usage/claude_usage.md", path, sizeof(path)), &len);
    CHECK(text);
    if (!text) return;
    const u64 now = local_ms(2026, 12, 4, 9, 0);
    PlanUsage* p = (PlanUsage*)calloc(1, sizeof(PlanUsage));
    CHECK(plan_parse_usage_text(text, len, now, p));
    CHECKF(!strcmp(p->plan, "max"), "plan '%s'", p->plan);
    // Only the Limits section counts: the session table and "What's using your limits?" percentages don't.
    CHECKF(p->win_count == 2, "%u windows", p->win_count);
    if (p->win_count == 2) {
        CHECKF(p->win[0].kind == PW_WEEK && !strcmp(p->win[0].label, "Weekly") && p->win[0].pct == 21.0f, "%u %s %f", p->win[0].kind,
               p->win[0].label, p->win[0].pct);
        CHECKF(p->win[1].kind == PW_WEEK_MODEL && !strcmp(p->win[1].label, "Weekly \xC2\xB7 Fable") && p->win[1].pct == 0.0f, "%s", p->win[1].label);
        CHECKF(p->win[0].resets_ms == local_ms(2026, 12, 11, 1, 0), "%llu", (unsigned long long)p->win[0].resets_ms);
        CHECK(p->win[1].resets_ms == p->win[0].resets_ms && !p->win[0].resets_text[0]);
    }
    CHECK(p->windows_ms == now);
    free(p);
    free(text);
}

TEST(test_plan_parse_variants, "plan usage: 5-hour + per-model windows, Claude Code's plain /usage, junk") {
    const u64 now = local_ms(2026, 12, 4, 13, 5);
    PlanUsage* p = (PlanUsage*)calloc(1, sizeof(PlanUsage));
    // The adapter's renderer with every window (format of usage-markdown.js).
    const char* md =
        "## Usage\n\n> Claude Pro subscription usage\n\n### Limits\n\n"
        "**5-hour limit** \xE2\x80\x94 **42%** \xC2\xB7 Resets Dec 4, 2:30 PM PST\n\n`\xE2\x96\x88\xE2\x96\x91`\n\n"
        "**Weekly \xC2\xB7 all models** \xE2\x80\x94 **18.5%** \xC2\xB7 Resets Dec 9, 9:00 AM PST\n\n"
        "**Weekly \xC2\xB7 Opus 5** \xE2\x80\x94 **63%**\n\n---\n\n### This session\n\n| $0.18 | 3s | 1m |\n";
    CHECK(parse(md, now, p));
    CHECKF(!strcmp(p->plan, "Pro") && p->win_count == 3, "%s %u", p->plan, p->win_count);
    const PlanWindow* five = plan_window(p, PW_SESSION);
    CHECK(five && five->pct == 42.0f && five->resets_ms == local_ms(2026, 12, 4, 14, 30) && !strcmp(five->label, "5-hour"));
    const PlanWindow* week = plan_window(p, PW_WEEK);
    CHECK(week && week->pct > 18.4f && week->pct < 18.6f && week->resets_ms == local_ms(2026, 12, 9, 9, 0));
    const PlanWindow* opus = plan_window(p, PW_WEEK_MODEL);
    CHECKF(opus && !strcmp(opus->label, "Weekly \xC2\xB7 Opus 5") && opus->pct == 63.0f && !opus->resets_ms, "%s", opus ? opus->label : "-");
    CHECK(plan_window_max(p) == opus);

    // Claude Code's own output (the adapter forwards it when the structured call fails): title line, bar line,
    // reset line; a reset time without a date that already passed today is tomorrow's.
    const char* plain =
        " Current session\n \xE2\x96\x88\xE2\x96\x88\xE2\x96\x8C                    15% used\n Resets 12:59pm (America/Los_Angeles)\n\n"
        " Current week (all models)\n \xE2\x96\x88\xE2\x96\x88\xE2\x96\x88\xE2\x96\x88     29% used\n Resets Dec 30, 9:59am (America/Los_Angeles)\n\n"
        " Current week (Sonnet only)\n                      3% used\n";
    CHECK(parse(plain, now, p));
    CHECKF(p->win_count == 3, "%u", p->win_count);
    five = plan_window(p, PW_SESSION);
    CHECK(five && five->pct == 15.0f && five->resets_ms == local_ms(2026, 12, 5, 12, 59));
    week = plan_window(p, PW_WEEK);
    CHECK(week && week->pct == 29.0f && week->resets_ms == local_ms(2026, 12, 30, 9, 59));
    opus = plan_window(p, PW_WEEK_MODEL);
    CHECKF(opus && !strcmp(opus->label, "Weekly \xC2\xB7 Sonnet only") && opus->pct == 3.0f, "%s", opus ? opus->label : "-");

    // A reset date earlier in the year is next year's; unreadable resets keep their text.
    const char* jan = "**Weekly \xC2\xB7 all models** \xE2\x80\x94 **5%** \xC2\xB7 Resets Jan 2, 3:00 AM UTC\n"
                      "**5-hour limit** \xE2\x80\x94 **7%** \xC2\xB7 Resets soon-ish\n";
    CHECK(parse(jan, now, p));
    week = plan_window(p, PW_WEEK);
    CHECK(week && week->resets_ms == local_ms(2027, 1, 2, 3, 0));
    five = plan_window(p, PW_SESSION);
    CHECKF(five && !five->resets_ms && !strcmp(five->resets_text, "soon-ish"), "'%s'", five ? five->resets_text : "-");

    // Nothing usable: no windows, no crash (huge numbers, lone % signs, very long lines, NULs).
    CHECK(!parse("Unknown command: /usage\n", now, p) && p->win_count == 0);
    CHECK(!parse("%%%\n 250% used\n**x** \xE2\x80\x94 **%**\n", now, p));
    Vec<char> big = {};
    for (u32 i = 0; i < 3000; ++i) vec_push(&big, (char)(i % 7 ? 'a' + i % 26 : '%'));
    vec_push(&big, '\0');
    parse(big.data, now, p);
    char nul[] = "**5-hour limit** \xE2\x80\x94 **9%**\0 Resets 1:00 PM\n";
    memset(p, 0, sizeof(*p));
    CHECK(plan_parse_usage_text(nul, sizeof(nul) - 1, now, p) && p->win[0].pct == 9.0f);
    vec_free(&big);
    free(p);
}

TEST(test_plan_rate_store, "plan usage: rate-limit events fold into windows; per-account store") {
    plan_usage_clear();
    CHECK(plan_pct(0.42) > 41.9f && plan_pct(0.42) < 42.1f && plan_pct(63.0) == 63.0f && plan_pct(-1) < 0 && plan_pct(500) == 100.0f);
    char label[48];
    CHECK(plan_kind_of_type("five_hour", label, sizeof(label)) == PW_SESSION && !strcmp(label, "5-hour"));
    CHECK(plan_kind_of_type("seven_day_opus", label, sizeof(label)) == PW_WEEK_MODEL && !strcmp(label, "Weekly \xC2\xB7 Opus"));
    CHECK(plan_kind_of_type("mystery", label, sizeof(label)) == PW_OTHER && !strcmp(label, "mystery"));

    const u64 now = 1765000000000ull;
    PlanRateEvent e = {};
    e.status = PLS_WARNING;
    str_copy(e.type, sizeof(e.type), "five_hour");
    e.utilization = 0.91;
    e.resets_ms = now + 3600 * 1000;
    plan_usage_note_rate(7, &e, now);
    e.status = PLS_ALLOWED;
    str_copy(e.type, sizeof(e.type), "seven_day");
    e.utilization = -1;         // no utilization: the window keeps what it had (none yet: not created)
    e.resets_ms = 0;
    plan_usage_note_rate(7, &e, now + 1);
    PlanUsage p;
    CHECK(plan_usage_get(7, &p));
    CHECK(p.status == PLS_ALLOWED && !strcmp(p.status_type, "seven_day") && p.win_count == 1);
    CHECK(p.win[0].kind == PW_SESSION && p.win[0].pct > 90.9f && p.win[0].pct < 91.1f && p.win[0].resets_ms == now + 3600 * 1000);

    // /usage replaces the windows; context and cost come from turns; refresh bookkeeping.
    PlanUsage parsed = {};
    str_copy(parsed.plan, sizeof(parsed.plan), "max");
    parsed.win_count = 1;
    parsed.win[0].kind = PW_WEEK;
    parsed.win[0].pct = 21.0f;
    str_copy(parsed.win[0].label, sizeof(parsed.win[0].label), "Weekly");
    plan_usage_set_windows(7, &parsed, now + 2);
    plan_usage_note_context(7, 76000, 200000, 0.18, now + 3);
    plan_usage_note_context(7, 80000, 0, -1.0, now + 4);        // size / cost not sent: kept
    CHECK(plan_usage_get(7, &p) && p.win_count == 1 && p.win[0].pct == 21.0f && !strcmp(p.plan, "max"));
    CHECK(p.ctx_used == 80000 && p.ctx_size == 200000 && p.session_cost_usd > 0.179 && p.session_cost_usd < 0.181);
    CHECK(plan_usage_begin_refresh(7, 600000, now + 5) && !plan_usage_begin_refresh(7, 0, now + 6));     // one at a time
    plan_usage_set_refreshing(7, false, now + 7);
    CHECK(!plan_usage_begin_refresh(7, 600000, now + 8) && plan_usage_begin_refresh(7, 600000, now + 7 + 600000));
    plan_usage_set_note(9, "Codex doesn't report plan usage to other apps.", true, now);
    CHECK(plan_usage_get(9, &p) && p.unavailable && strstr(p.note, "Codex"));
    CHECK(!plan_usage_get(8, &p) && p.session_cost_usd < 0 && !p.win_count);
    plan_usage_forget(7);
    CHECK(!plan_usage_get(7, &p));
    plan_usage_clear();
}

TEST(test_usage_fmt, "usage texts: account rows, status line, footer, effort default label") {
    char out[256];
    ufmt_tokens(950, out, sizeof(out));
    CHECK(!strcmp(out, "950"));
    ufmt_tokens(1234567, out, sizeof(out));
    CHECK(!strcmp(out, "1.2M"));
    ufmt_cost(3400000, out, sizeof(out));
    CHECK(!strcmp(out, "$3.40"));
    ufmt_cost(5000, out, sizeof(out));
    CHECK(!strcmp(out, "<$0.01"));
    ufmt_cost(0, out, sizeof(out));
    CHECK(!out[0]);

    const u64 now = local_ms(2026, 12, 4, 9, 0);
    PlanUsage p = {};
    p.session_cost_usd = -1;
    p.win_count = 3;
    p.win[0] = { PW_SESSION, "5-hour", 42.0f, local_ms(2026, 12, 4, 14, 30), "" };
    p.win[1] = { PW_WEEK, "Weekly", 18.0f, local_ms(2026, 12, 9, 9, 0), "" };
    p.win[2] = { PW_WEEK_MODEL, "Weekly \xC2\xB7 Opus", 12.0f, 0, "" };
    ufmt_plan_short(&p, now, out, sizeof(out));
    CHECKF(!strcmp(out, "5h 42% \xC2\xB7 week 18% \xC2\xB7 resets 14:30"), "%s", out);
    p.win[2].pct = 64.0f;        // the tighter model window joins
    p.status = PLS_REJECTED;
    ufmt_plan_short(&p, now, out, sizeof(out));
    CHECKF(!strcmp(out, "limit reached \xC2\xB7 5h 42% \xC2\xB7 week 18% \xC2\xB7 Opus 64% \xC2\xB7 resets 14:30"), "%s", out);
    PlanUsage none = {};
    ufmt_plan_short(&none, now, out, sizeof(out));
    CHECK(!out[0]);
    ufmt_reset(local_ms(2026, 12, 9, 9, 5), now, out, sizeof(out));
    CHECKF(strstr(out, "09:05") && strlen(out) > 5, "%s", out);         // "Wed 09:05"
    ufmt_reset(local_ms(2026, 12, 20, 9, 5), now, out, sizeof(out));
    CHECKF(!strcmp(out, "20 Dec"), "%s", out);

    ufmt_api_short(1234567, 3400000, out, sizeof(out));
    CHECKF(!strcmp(out, "today 1.2M tok \xC2\xB7 $3.40"), "%s", out);
    ufmt_api_short(0, 0, out, sizeof(out));
    CHECK(!out[0]);

    // Effort selector "Default" item: harness → the vendor decides (or reports its level); native → the model's.
    ufmt_effort_default("Claude Code", "", nullptr, out, sizeof(out));
    CHECKF(!strcmp(out, "Default (Claude Code decides)"), "%s", out);
    ufmt_effort_default("Claude Code", "Default", nullptr, out, sizeof(out));
    CHECK(!strcmp(out, "Default (Claude Code decides)"));
    ufmt_effort_default("Claude Code", "High", nullptr, out, sizeof(out));
    CHECK(!strcmp(out, "Default (Claude Code: High)"));
    ufmt_effort_default(nullptr, nullptr, "Medium", out, sizeof(out));
    CHECK(!strcmp(out, "Default (Medium)"));

    FooterIn f = {};
    f.model = "Opus 5.5";
    f.effort = EFF_HIGH;
    f.usage = { 200, 300, 1000, 0, 0 };
    f.cost_micro = 20000;
    f.time_ms = local_ms(2026, 12, 4, 8, 50);
    ufmt_time(f.time_ms, out, sizeof(out));
    CHECKF(!strcmp(out, "08:50"), "%s", out);
    ufmt_time(0, out, sizeof(out));
    CHECK(!out[0]);
    ufmt_footer(&f, out, sizeof(out));
    CHECKF(!strcmp(out, "Opus 5.5 \xC2\xB7 high \xC2\xB7 1.2k in / 300 out \xC2\xB7 $0.02 \xC2\xB7 08:50"), "%s", out);
    f.effort = EFF_DEFAULT;     // not recorded / agent default, no tokens (harness without a usage report), no cost
    f.usage = {};
    f.cost_micro = 0;
    ufmt_footer(&f, out, sizeof(out));
    CHECKF(!strcmp(out, "Opus 5.5 \xC2\xB7 08:50"), "%s", out);

    StatusIn s = {};
    s.ctx_used = 76000;
    s.ctx_size = 200000;
    p.status = PLS_ALLOWED;
    p.win[2].pct = 12.0f;
    s.plan = &p;
    s.session_cost_micro = 180000;
    s.req_remaining = s.req_limit = s.tok_remaining = s.tok_limit = -1;
    s.now_ms = now;
    ufmt_status(&s, out, sizeof(out));
    CHECKF(!strcmp(out, "ctx 38% \xC2\xB7 5h 42% \xC2\xB7 week 18% \xC2\xB7 $0.18"), "%s", out);
    // API key: rate-limit headroom and the session's tokens instead of plan windows.
    StatusIn k = {};
    k.ctx_used = 12000;
    k.ctx_size = 1000000;
    k.session_in = 48200;
    k.session_out = 3900;
    k.session_cost_micro = 412000;
    k.req_remaining = 45;
    k.req_limit = 50;
    k.tok_remaining = k.tok_limit = -1;
    ufmt_status(&k, out, sizeof(out));
    CHECKF(!strcmp(out, "ctx 1% \xC2\xB7 45/50 req \xC2\xB7 48.2k in / 3.9k out \xC2\xB7 $0.41"), "%s", out);
    StatusIn z = {};
    z.req_remaining = z.req_limit = z.tok_remaining = z.tok_limit = -1;
    ufmt_status(&z, out, sizeof(out));
    CHECK(!out[0]);
}
