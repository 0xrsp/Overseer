// Harness effort / settings (agent/harness_internal.h): what has to change on the agent, applying it with the
// agent's answers as the truth, refusals → notices; and the usage decoding of claude-agent-acp messages (shapes
// from the real adapter 0.114.0: usage_update `_meta["_claude/rateLimit"]` = SDKRateLimitInfo, the prompt
// response's `usage`).
#include "acp/acp.h"
#include "agent/harness_internal.h"
#include "core/json.h"
#include "core/str.h"
#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

void add_option(AcpConfig* c, const char* id, const char* category, const char* current, const char* const* values, u32 n) {
    AcpConfigOption* o = &c->options[c->count++];
    memset(o, 0, sizeof(*o));
    str_copy(o->id, sizeof(o->id), id);
    str_copy(o->category, sizeof(o->category), category);
    str_copy(o->type, sizeof(o->type), "select");
    str_copy(o->current, sizeof(o->current), current);
    o->first_value = c->value_count;
    for (u32 i = 0; i < n; ++i) {
        AcpSelectValue* v = &c->values[c->value_count++];
        memset(v, 0, sizeof(*v));
        str_copy(v->value, sizeof(v->value), values[2 * i]);
        str_copy(v->name, sizeof(v->name), values[2 * i + 1]);
        ++o->value_count;
    }
}

const char* const MODELS[] = { "default", "Default (recommended)", "opus", "Opus 5.5", "haiku", "Haiku 4.5" };
const char* const EFFORTS[] = { "default", "Default", "low", "Low", "medium", "Medium", "high", "High", "xhigh", "Xhigh", "max", "Max" };
const char* const HAIKU_EFFORTS[] = { "default", "Default", "low", "Low", "high", "High" };

// What claude-agent-acp's session/new answers (models + effort as config options, modes as modes).
AcpSessionInfo* claude_info(const char* effort_current) {
    AcpSessionInfo* in = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    in->has_config = true;
    add_option(&in->config, "model", "model", "default", MODELS, 3);
    add_option(&in->config, "effort", "thought_level", effort_current, EFFORTS, 6);
    in->has_modes = true;
    const char* modes[][2] = { { "default", "Default" }, { "acceptEdits", "Accept Edits" }, { "plan", "Plan" }, { "bypassPermissions", "Bypass" } };
    for (auto& m : modes) {
        str_copy(in->modes.modes[in->modes.count].id, 64, m[0]);
        str_copy(in->modes.modes[in->modes.count++].name, 96, m[1]);
    }
    str_copy(in->modes.current, sizeof(in->modes.current), "default");
    return in;
}

const AcpConfigOption* option(const AcpSessionInfo* in, const char* id) {
    for (u32 i = 0; i < in->config.count; ++i)
        if (!strcmp(in->config.options[i].id, id)) return &in->config.options[i];
    return nullptr;
}

// A fake agent: a model switch to haiku narrows the effort values (like the adapter rebuilding the option);
// "xhigh" / "max" are refused with the adapter's -32602 message; every call is logged.
struct FakeAgent {
    char log[512];
    u32 calls;
};

bool fake_set(void* user, const HarnessChange* ch, AcpSessionInfo* info, char* err, u32 cap) {
    FakeAgent* f = (FakeAgent*)user;
    ++f->calls;
    char entry[160];
    snprintf(entry, sizeof(entry), "%s%u:%s=%s", f->log[0] ? " " : "", ch->what, ch->what == 2 ? "mode" : ch->id, ch->value);
    str_append(f->log, sizeof(f->log), entry);
    if (ch->what == 0 && !strcmp(ch->id, "effort") && (!strcmp(ch->value, "xhigh") || !strcmp(ch->value, "max"))) {
        snprintf(err, cap, "session/set_config_option: error -32602: Invalid params: Invalid value for config option effort: %s", ch->value);
        return false;
    }
    if (ch->what == 0 && !strcmp(ch->id, "model")) {
        AcpConfig fresh = {};
        add_option(&fresh, "model", "model", ch->value, MODELS, 3);
        const AcpConfigOption* eff = option(info, "effort");
        const char* cur = eff ? eff->current : "default";
        if (!strcmp(ch->value, "haiku")) add_option(&fresh, "effort", "thought_level", !strcmp(cur, "medium") ? "default" : cur, HAIKU_EFFORTS, 3);
        else add_option(&fresh, "effort", "thought_level", cur, EFFORTS, 6);
        info->config = fresh;
        return true;
    }
    if (ch->what == 0) {
        for (u32 i = 0; i < info->config.count; ++i)
            if (!strcmp(info->config.options[i].id, ch->id)) str_copy(info->config.options[i].current, sizeof(info->config.options[i].current), ch->value);
        return true;
    }
    if (ch->what == 2) str_copy(info->modes.current, sizeof(info->modes.current), ch->value);
    return true;
}

}  // namespace

TEST(test_harness_effort_plan, "harness effort: settings → config option / mode changes (default clears a pin)") {
    AcpSessionInfo* in = claude_info("default");
    HarnessChange ch[3];
    // Opus + High + Ask: model and effort change; the mode is already "default".
    u32 n = hconn_plan_changes(in, "opus", EFF_HIGH, PERM_ASK, ch);
    CHECKF(n == 2, "%u", n);
    if (n == 2) {
        CHECK(ch[0].what == 0 && ch[0].setting == HSET_MODEL && !strcmp(ch[0].id, "model") && !strcmp(ch[0].value, "opus") && !strcmp(ch[0].name, "Opus 5.5"));
        CHECK(ch[1].what == 0 && ch[1].setting == HSET_EFFORT && !strcmp(ch[1].id, "effort") && !strcmp(ch[1].value, "high") && !strcmp(ch[1].name, "High"));
    }
    // Extra high maps to the agent's "xhigh"; the mode goes through session/set_mode.
    n = hconn_plan_changes(in, "", EFF_XHIGH, PERM_PLAN, ch);
    CHECK(n == 2 && !strcmp(ch[0].value, "xhigh") && ch[1].what == 2 && ch[1].setting == HSET_MODE && !strcmp(ch[1].value, "plan"));
    // Default while the agent runs a pinned level: back to the agent's own "default" (un-pins); nothing when it is.
    str_copy(in->config.options[1].current, sizeof(in->config.options[1].current), "high");
    n = hconn_plan_changes(in, "", EFF_DEFAULT, PERM_ASK, ch);
    CHECK(n == 1 && ch[0].setting == HSET_EFFORT && !strcmp(ch[0].value, "default"));
    str_copy(in->config.options[1].current, sizeof(in->config.options[1].current), "default");
    CHECK(hconn_plan_changes(in, "", EFF_DEFAULT, PERM_ASK, ch) == 0);
    // A level the agent doesn't offer / a model it doesn't list: nothing to send.
    CHECK(hconn_plan_changes(in, "gpt-9", EFF_MINIMAL, PERM_ASK, ch) == 0);

    char text[256];
    hconn_failure_text(&ch[0], "session/set_config_option: error -32602: Invalid params", text, sizeof(text));
    HarnessChange eff = {};
    eff.setting = HSET_EFFORT;
    str_copy(eff.value, sizeof(eff.value), "high");
    str_copy(eff.name, sizeof(eff.name), "High");
    hconn_failure_text(&eff, "session/set_config_option: error -32603: Internal error: control request failed", text, sizeof(text));
    CHECKF(!strcmp(text, "Couldn't set effort to High: error -32603: Internal error: control request failed"), "%s", text);
    hconn_failure_text(&eff, "", text, sizeof(text));
    CHECK(!strcmp(text, "Couldn't set effort to High: the agent refused"));
    free(in);
}

TEST(test_harness_effort_apply, "harness effort: apply re-plans after a model switch, agent's answer is the truth, refusal → one notice") {
    AcpSessionInfo* in = claude_info("default");
    FakeAgent f = {};
    Vec<char> notices = {};
    // Opus + High + Auto-edit: three calls, all accepted; the info reflects the agent.
    CHECK(hconn_apply_changes(in, "opus", EFF_HIGH, PERM_AUTO_EDIT, fake_set, &f, &notices));
    CHECKF(!strcmp(f.log, "0:model=opus 0:effort=high 2:mode=acceptEdits"), "%s", f.log);
    CHECK(!notices.count);
    CHECK(!strcmp(option(in, "model")->current, "opus") && !strcmp(option(in, "effort")->current, "high") && !strcmp(in->modes.current, "acceptEdits"));
    // Nothing left to do: no calls.
    f = {};
    CHECK(!hconn_apply_changes(in, "opus", EFF_HIGH, PERM_AUTO_EDIT, fake_set, &f, &notices) && f.calls == 0);

    // Max is refused: one notice with the agent's error, not retried; the other change still goes through.
    f = {};
    CHECK(hconn_apply_changes(in, "opus", EFF_MAX, PERM_ASK, fake_set, &f, &notices));
    CHECKF(!strcmp(f.log, "0:effort=max 2:mode=default"), "%s", f.log);
    CHECKF(notices.count && !strcmp(notices.data, "Couldn't set effort to Max: error -32602: Invalid params: Invalid value for config option effort: max"),
           "%s", notices.data ? notices.data : "(none)");
    CHECK(!strcmp(option(in, "effort")->current, "high"));      // the agent kept its value
    notices.count = 0;

    // Switching to haiku narrows the levels: Medium isn't offered there → nothing sent for it after the switch.
    f = {};
    CHECK(hconn_apply_changes(in, "haiku", EFF_MEDIUM, PERM_ASK, fake_set, &f, &notices));
    CHECKF(!strcmp(f.log, "0:model=haiku"), "%s", f.log);
    CHECK(!notices.count && !strcmp(option(in, "effort")->current, "high"));
    vec_free(&notices);
    free(in);
}

TEST(test_harness_usage_decode, "harness usage: usage_update rate limit (SDKRateLimitInfo), prompt response usage") {
    JsonDoc d = {};
    // _meta of a usage_update the adapter sends after a rate_limit_event (resetsAt in epoch seconds).
    const char* meta = R"({"_claude/rateLimit":{"status":"allowed_warning","resetsAt":1765443600,"rateLimitType":"five_hour",)"
                       R"("utilization":0.91,"isUsingOverage":false,"surpassedThreshold":0.9},"_claude/model":"claude-opus-5-5"})";
    CHECK(json_parse(&d, meta, (u32)strlen(meta)));
    AcpRateLimit r;
    CHECK(acp_decode_rate_limit(&d, json_get(&d, 0, "_claude/rateLimit"), &r));
    CHECK(r.has && r.status == ACP_LIMIT_WARNING && !strcmp(r.type, "five_hour") && r.utilization > 0.90 && r.utilization < 0.92);
    CHECK(r.resets_ms == 1765443600000ull && !r.overage);
    json_free(&d);
    // ms on the wire, a rejected seven-day window, overage.
    const char* rej = R"({"status":"rejected","resetsAt":1765443600000,"rateLimitType":"seven_day","isUsingOverage":true})";
    CHECK(json_parse(&d, rej, (u32)strlen(rej)) && acp_decode_rate_limit(&d, 0, &r));
    CHECK(r.status == ACP_LIMIT_REJECTED && !strcmp(r.type, "seven_day") && r.utilization < 0 && r.resets_ms == 1765443600000ull && r.overage);
    json_free(&d);
    // Garbage: unknown status, absurd numbers, wrong types.
    const char* bad = R"({"status":"maybe","resetsAt":"soon"})";
    CHECK(json_parse(&d, bad, (u32)strlen(bad)) && !acp_decode_rate_limit(&d, 0, &r) && !r.has);
    json_free(&d);
    const char* odd = R"({"status":"allowed","resetsAt":1e300,"utilization":-5,"rateLimitType":12})";
    CHECK(json_parse(&d, odd, (u32)strlen(odd)) && acp_decode_rate_limit(&d, 0, &r));
    CHECK(r.status == ACP_LIMIT_ALLOWED && !r.resets_ms && r.utilization < 0 && !r.type[0]);
    json_free(&d);
    CHECK(json_parse(&d, "[1]", 3) && !acp_decode_rate_limit(&d, 0, &r));
    json_free(&d);

    // The /usage prompt response of the real adapter (a local command: zero tokens), and a turn with tokens.
    AcpTurnUsage u;
    const char* resp = R"({"stopReason":"end_turn","usage":{"inputTokens":0,"outputTokens":0,"cachedReadTokens":0,"cachedWriteTokens":0,"totalTokens":0},)"
                       R"("_meta":{"quota":{"token_count":{"totalTokens":0},"model_usage":[]}}})";
    CHECK(json_parse(&d, resp, (u32)strlen(resp)));
    acp_decode_turn_usage(&d, 0, &u);
    CHECK(u.has && !u.input && !u.output && !u.total);
    json_free(&d);
    const char* turn = R"({"stopReason":"end_turn","usage":{"inputTokens":12,"outputTokens":340,"cachedReadTokens":51000,"cachedWriteTokens":800,"totalTokens":52152}})";
    CHECK(json_parse(&d, turn, (u32)strlen(turn)));
    acp_decode_turn_usage(&d, 0, &u);
    CHECK(u.has && u.input == 12 && u.output == 340 && u.cache_read == 51000 && u.cache_write == 800 && u.total == 52152);
    json_free(&d);
    CHECK(json_parse(&d, R"({"stopReason":"end_turn"})", 25));
    acp_decode_turn_usage(&d, 0, &u);
    CHECK(!u.has);
    json_free(&d);
}
