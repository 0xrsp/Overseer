// Anthropic adapter: request bodies (parsed back and checked field by field), error bodies, model list paging.
#include "zc/json.h"
#include "llm/models.h"
#include "llm/provider.h"
#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

// Node at a dotted path ("messages.1.content.0.type"); numeric segments index arrays.
u32 jpath(const JsonDoc* d, const char* path) {
    u32 n = 0;
    char seg[64];
    while (*path && n != JSON_NONE) {
        u32 k = 0;
        while (*path && *path != '.' && k + 1 < sizeof(seg)) seg[k++] = *path++;
        seg[k] = 0;
        if (*path == '.') ++path;
        const JsonNode* x = json_node(d, n);
        if (x && x->kind == JSON_ARRAY && seg[0] >= '0' && seg[0] <= '9') {
            u32 i = (u32)atoi(seg), c = x->first;
            while (c != JSON_NONE && i--) c = json_node(d, c)->next;
            n = c;
        } else {
            n = json_get(d, n, seg);
        }
    }
    return n;
}

const char* jstr(const JsonDoc* d, const char* path) { return json_str(d, jpath(d, path)); }
u32 jcount(const JsonDoc* d, const char* path) {
    const JsonNode* x = json_node(d, jpath(d, path));
    return x ? x->count : 0;
}
bool jhas(const JsonDoc* d, const char* path) { return jpath(d, path) != JSON_NONE; }

u32 count_sub(const char* s, const char* sub) {
    u32 n = 0;
    for (const char* p = strstr(s, sub); p; p = strstr(p + 1, sub)) ++n;
    return n;
}

const ProviderAdapter* adapter() { return provider_adapter(PROV_ANTHROPIC); }

// Builds the request and parses it into `d`; the raw body stays in `body` (NUL-terminated).
bool build(const Transcript* t, const RequestOpts* o, JsonDoc* d, Vec<char>* body) {
    char path[64];
    body->count = 0;
    if (!adapter()->build_request(t, o, path, sizeof(path), body)) return false;
    vec_push(body, (char)0);
    --body->count;
    CHECKF(!strcmp(path, "/v1/messages"), "path %s", path);
    const bool ok = json_parse(d, body->data, body->count);
    CHECKF(ok, "request is not JSON: %s", d->err);
    return ok;
}

Part* add_part(Transcript* t, u32 m, u8 kind, u8 provider) {
    Part* p = tr_add_part(t, m, kind);
    p->provider = provider;
    return p;
}

}  // namespace

TEST(test_anthropic_request_full, "anthropic: request body, merged turns, cache breakpoints, tools, system") {
    Transcript t = {};
    u32 m = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, m, "What is in this picture?");
    {
        const u32 mt = tr_str(&t, "image/jpeg"), data = tr_str(&t, "aGVsbG8=");
        Part* p = add_part(&t, m, PART_IMAGE, PROV_NONE);
        p->text = mt;
        p->data = data;
    }
    m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    {
        const u32 txt = tr_str(&t, "Let me look."), sig = tr_str(&t, "SIG_A");
        Part* p = add_part(&t, m, PART_THINKING, PROV_ANTHROPIC);
        p->text = txt;
        p->opaque = sig;
    }
    tr_add_notice(&t, m, "UI only");
    tr_add_text(&t, m, "I'll read the file.");
    tr_add_tool_call(&t, m, "toolu_1", "read", "{\"path\":\"a.txt\"}");
    m = tr_add_msg(&t, ROLE_USER);
    tr_add_tool_result(&t, m, "toolu_1", "no such file", 12, true);
    m = tr_add_msg(&t, ROLE_USER);                  // consecutive user turn: merged, after the tool result
    tr_add_text(&t, m, "Try b.txt");
    m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_OPENAI, 2, "gpt-6");
    {
        const u32 txt = tr_str(&t, "foreign reasoning"), enc = tr_str(&t, "gAAAA");
        Part* p = add_part(&t, m, PART_THINKING, PROV_OPENAI);      // other provider: dropped
        p->text = txt;
        p->opaque = enc;
    }
    tr_add_tool_call(&t, m, "call:9/x", "read", "{not json");      // id sanitized, bad args → {}
    m = tr_add_msg(&t, ROLE_USER);
    tr_add_tool_result(&t, m, "call:9/x", "contents of b", 13, false);

    const ToolSpec tools[] = {
        { "read", "Read a file", "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}" },
        { "glob", "Find files", "not a schema" },
    };
    RequestOpts o = {};
    o.model = "claude-opus-5-5";
    o.effort = EFF_XHIGH;
    o.system_cached = "You are a coding agent.";
    o.system_rest = "Project rules.";
    o.system_dynamic = "Date: 2026-12-05";
    o.tools = tools;
    o.tool_count = 2;
    o.flags = REQ_WEB_SEARCH;

    JsonDoc d = {};
    Vec<char> body = {};
    if (build(&t, &o, &d, &body)) {
        if (g_verbose) printf("%s\n", body.data);
        CHECK(!strcmp(jstr(&d, "model"), "claude-opus-5-5"));
        CHECK(!strcmp(jstr(&d, "max_tokens"), "64000"));
        CHECK(json_kind(&d, jpath(&d, "stream")) == JSON_TRUE);
        CHECK(!jhas(&d, "temperature") && !jhas(&d, "top_p"));
        CHECK(!strcmp(jstr(&d, "thinking.type"), "adaptive") && !strcmp(jstr(&d, "thinking.display"), "summarized"));
        CHECK(!strcmp(jstr(&d, "output_config.effort"), "xhigh"));
        // tools: two client tools (cache on the last), then web search
        CHECK(jcount(&d, "tools") == 3);
        CHECK(!strcmp(jstr(&d, "tools.0.input_schema.required.0"), "path") && !jhas(&d, "tools.0.cache_control"));
        CHECK(!strcmp(jstr(&d, "tools.1.input_schema.type"), "object"));
        CHECK(!strcmp(jstr(&d, "tools.1.cache_control.type"), "ephemeral"));
        CHECK(!strcmp(jstr(&d, "tools.2.type"), "web_search_20260318") && !strcmp(jstr(&d, "tools.2.name"), "web_search"));
        CHECK(!strcmp(jstr(&d, "tools.2.allowed_callers.0"), "direct"));
        // system: breakpoint on the last static block (system_rest), then uncached system_dynamic
        CHECK(jcount(&d, "system") == 3);
        CHECK(!strcmp(jstr(&d, "system.0.text"), "You are a coding agent.") && !jhas(&d, "system.0.cache_control"));
        CHECK(!strcmp(jstr(&d, "system.1.text"), "Project rules.") && !strcmp(jstr(&d, "system.1.cache_control.type"), "ephemeral"));
        CHECK(!strcmp(jstr(&d, "system.2.text"), "Date: 2026-12-05") && !jhas(&d, "system.2.cache_control"));
        // messages: user, assistant, user (merged), assistant, user
        CHECKF(jcount(&d, "messages") == 5, "%u messages", jcount(&d, "messages"));
        CHECK(!strcmp(jstr(&d, "messages.0.role"), "user") && jcount(&d, "messages.0.content") == 2);
        CHECK(!strcmp(jstr(&d, "messages.0.content.1.type"), "image"));
        CHECK(!strcmp(jstr(&d, "messages.0.content.1.source.type"), "base64"));
        CHECK(!strcmp(jstr(&d, "messages.0.content.1.source.media_type"), "image/jpeg"));
        CHECK(!strcmp(jstr(&d, "messages.1.role"), "assistant") && jcount(&d, "messages.1.content") == 3);
        CHECK(!strcmp(jstr(&d, "messages.1.content.0.type"), "thinking"));
        CHECK(!strcmp(jstr(&d, "messages.1.content.0.signature"), "SIG_A"));
        CHECK(!strcmp(jstr(&d, "messages.1.content.2.type"), "tool_use"));
        CHECK(!strcmp(jstr(&d, "messages.1.content.2.input.path"), "a.txt"));
        CHECK(jcount(&d, "messages.2.content") == 2);
        CHECK(!strcmp(jstr(&d, "messages.2.content.0.type"), "tool_result"));
        CHECK(json_kind(&d, jpath(&d, "messages.2.content.0.is_error")) == JSON_TRUE);
        CHECK(!strcmp(jstr(&d, "messages.2.content.1.text"), "Try b.txt"));
        CHECK(jhas(&d, "messages.2.content.1.cache_control") && !jhas(&d, "messages.2.content.0.cache_control"));
        CHECK(jcount(&d, "messages.3.content") == 1);       // foreign thinking dropped
        CHECK(!strcmp(jstr(&d, "messages.3.content.0.id"), "call_9_x"));
        CHECK(json_kind(&d, jpath(&d, "messages.3.content.0.input")) == JSON_OBJECT && jcount(&d, "messages.3.content.0.input") == 0);
        CHECK(!strcmp(jstr(&d, "messages.4.content.0.tool_use_id"), "call_9_x"));
        CHECK(jhas(&d, "messages.4.content.0.cache_control"));
        CHECKF(count_sub(body.data, "cache_control") == 4, "%u breakpoints", count_sub(body.data, "cache_control"));
        CHECK(!strstr(body.data, "UI only") && !strstr(body.data, "foreign reasoning"));
    }

    // With no system_rest, breakpoint falls back to system_cached; system_dynamic stays uncached after it.
    o.system_rest = nullptr;
    if (build(&t, &o, &d, &body)) {
        CHECK(jcount(&d, "system") == 2);
        CHECK(!strcmp(jstr(&d, "system.0.text"), "You are a coding agent.") && jhas(&d, "system.0.cache_control"));
        CHECK(!strcmp(jstr(&d, "system.1.text"), "Date: 2026-12-05") && !jhas(&d, "system.1.cache_control"));
        CHECKF(count_sub(body.data, "cache_control") == 4, "%u breakpoints", count_sub(body.data, "cache_control"));
    }

    o.flags = REQ_NO_CACHE;
    o.tool_count = 0;
    if (build(&t, &o, &d, &body)) {
        CHECK(!strstr(body.data, "cache_control") && !jhas(&d, "tools"));
    }
    vec_free(&body);
    json_free(&d);
    tr_free(&t);
}

TEST(test_anthropic_request_thinking, "anthropic: thinking and effort parameters per model") {
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "hi");
    struct Case {
        const char* model;
        u8 effort;
        const char* thinking;       // thinking.type, "" = absent
        const char* effort_out;     // output_config.effort, "" = absent
        u32 budget;
    } cases[] = {
        { "claude-opus-5-5", EFF_DEFAULT, "adaptive", "", 0 },
        { "claude-opus-5-5", EFF_NONE, "adaptive", "low", 0 },           // can't turn off: nearest level
        { "claude-opus-5-5", EFF_MAX, "adaptive", "max", 0 },
        { "claude-sonnet-5-5", EFF_NONE, "between_tools", "", 0 },
        { "claude-haiku-5-5", EFF_NONE, "disabled", "", 0 },
        { "claude-haiku-5-5", EFF_MEDIUM, "adaptive", "medium", 0 },
        { "claude-fable-5-2", EFF_XHIGH, "adaptive", "xhigh", 0 },
        { "claude-opus-4-6", EFF_XHIGH, "adaptive", "max", 0 },           // no xhigh on 4.6
        { "claude-sonnet-4-6", EFF_NONE, "disabled", "", 0 },
        { "claude-opus-4-5-20251101", EFF_HIGH, "enabled", "high", 24000 },
        { "claude-opus-4-5", EFF_DEFAULT, "", "", 0 },
        { "claude-haiku-4-5-20251001", EFF_MEDIUM, "enabled", "", 10000 },
        { "claude-future-9", EFF_HIGH, "adaptive", "high", 0 },           // unknown: adaptive, conservative levels
    };
    JsonDoc d = {};
    Vec<char> body = {};
    for (const Case& c : cases) {
        RequestOpts o = {};
        o.model = c.model;
        o.effort = c.effort;
        if (!build(&t, &o, &d, &body)) continue;
        CHECKF(!strcmp(jstr(&d, "thinking.type"), c.thinking), "%s/%s: thinking %s", c.model, effort_id(c.effort), jstr(&d, "thinking.type"));
        CHECKF(!strcmp(jstr(&d, "output_config.effort"), c.effort_out), "%s/%s: effort %s", c.model, effort_id(c.effort), jstr(&d, "output_config.effort"));
        if (c.budget) CHECKF(!strcmp(jstr(&d, "thinking.budget_tokens"), c.budget == 24000 ? "24000" : "10000"), "%s budget", c.model);
        if (!strcmp(c.thinking, "between_tools") || !strcmp(c.thinking, "disabled")) CHECK(jcount(&d, "thinking") == 1);
    }
    RequestOpts o = {};
    o.model = "claude-haiku-4-5";
    o.max_output = 2000;            // too small for the minimum budget: thinking stays off
    o.effort = EFF_HIGH;
    if (build(&t, &o, &d, &body)) CHECK(!jhas(&d, "thinking") && !strcmp(jstr(&d, "max_tokens"), "2000"));
    o.model = "claude-sonnet-5-5";
    o.max_output = 500000;          // clamped to the model's limit
    if (build(&t, &o, &d, &body)) CHECK(!strcmp(jstr(&d, "max_tokens"), "128000"));
    o.model = nullptr;
    char path[64];
    CHECK(!adapter()->build_request(&t, &o, path, sizeof(path), &body));
    vec_free(&body);
    json_free(&d);
    tr_free(&t);
}

TEST(test_anthropic_errors, "anthropic: error bodies and retryability") {
    const ProviderAdapter* a = adapter();
    char msg[256];
    bool retry = false;
    const char* overloaded = "{\"type\":\"error\",\"error\":{\"type\":\"overloaded_error\",\"message\":\"Overloaded\"},\"request_id\":\"req_1\"}";
    CHECK(a->parse_error(529, overloaded, (u32)strlen(overloaded), msg, sizeof(msg), &retry));
    CHECK(retry && strstr(msg, "Overloaded") && strstr(msg, "overloaded_error"));
    const char* bad = "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"max_tokens: too large\"}}";
    CHECK(a->parse_error(400, bad, (u32)strlen(bad), msg, sizeof(msg), &retry));
    CHECK(!retry && strstr(msg, "max_tokens: too large"));
    const char* cap = "{\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":\"You have reached your API usage limits\","
                      "\"details\":{\"error_code\":\"enforced_spend_limit_reached\"}}}";
    CHECK(a->parse_error(429, cap, (u32)strlen(cap), msg, sizeof(msg), &retry) && !retry);
    const char* rate = "{\"type\":\"error\",\"error\":{\"type\":\"rate_limit_error\",\"message\":\"slow down\"}}";
    CHECK(a->parse_error(429, rate, (u32)strlen(rate), msg, sizeof(msg), &retry) && retry);
    const char* html = "<html>\r\nBad Gateway</html>";
    CHECK(!a->parse_error(502, html, (u32)strlen(html), msg, sizeof(msg), &retry));
    CHECK(retry && !strncmp(msg, "HTTP 502: ", 10) && !strchr(msg, '\r'));
    char tiny[8];
    a->parse_error(529, overloaded, (u32)strlen(overloaded), tiny, sizeof(tiny), &retry);
    CHECK(strlen(tiny) == 7);
}

TEST(test_anthropic_models, "anthropic: model list parsing and paging") {
    const ProviderAdapter* a = adapter();
    CHECK(!strcmp(a->models_path, "/v1/models?limit=1000") && !strcmp(a->default_base_url, "https://api.anthropic.com"));
    const char* page1 = "{\"data\":[{\"type\":\"model\",\"id\":\"claude-opus-5-5\",\"display_name\":\"Claude Opus 5.5\","
                        "\"max_input_tokens\":1000000,\"max_tokens\":128000,\"capabilities\":null},"
                        "{\"type\":\"model\",\"id\":\"claude-haiku-4-5-20251001\",\"display_name\":\"Claude Haiku 4.5\",\"max_input_tokens\":null}],"
                        "\"first_id\":\"claude-opus-5-5\",\"has_more\":true,\"last_id\":\"claude-haiku-4-5-20251001\"}";
    Vec<ModelInfo> list = {};
    char next[128];
    CHECK(a->parse_models(page1, (u32)strlen(page1), &list, next, sizeof(next)));
    CHECK(list.count == 2 && !strcmp(list.data[0].name, "Claude Opus 5.5"));
    CHECK(list.data[0].context == 1000000 && list.data[0].max_output == 128000 && list.data[1].context == 0);
    CHECK(!strcmp(next, "/v1/models?limit=1000&after_id=claude-haiku-4-5-20251001"));
    const char* page2 = "{\"data\":[{\"id\":\"claude-x y\"}],\"has_more\":false,\"last_id\":\"claude-x y\"}";
    CHECK(a->parse_models(page2, (u32)strlen(page2), &list, next, sizeof(next)));
    CHECK(list.count == 3 && !strcmp(list.data[2].name, "claude-x y") && next[0] == 0);
    const char* odd = "{\"data\":[],\"has_more\":true,\"last_id\":\"a b&c\"}";
    CHECK(a->parse_models(odd, (u32)strlen(odd), &list, next, sizeof(next)) && !strcmp(next, "/v1/models?limit=1000&after_id=a%20b%26c"));
    CHECK(!a->parse_models("{\"data\":", 8, &list, next, sizeof(next)));
    vec_free(&list);
}

TEST(test_anthropic_auth, "anthropic: auth headers") {
    Vec<char> h = {};
    adapter()->auth_headers("sk-ant-test\r\nX-Evil: 1", &h);
    vec_push(&h, (char)0);
    CHECK(strstr(h.data, "x-api-key: sk-ant-testX-Evil:1\r\n") != nullptr);
    CHECK(strstr(h.data, "anthropic-version: 2026-10-21\r\n") && strstr(h.data, "content-type: application/json\r\n"));
    CHECK(count_sub(h.data, "\r\n") == 3);
    vec_free(&h);
}

TEST(test_anthropic_model_rows, "anthropic: model rows") {
    const ModelCaps* m = model_find(PROV_ANTHROPIC, "claude-opus-5-5");
    CHECK(m && m->effort_default == EFF_MEDIUM && (m->effort_mask & effort_bit(EFF_MAX)) && !(m->flags & MF_THINKING_OFF));
    CHECK(model_find(PROV_ANTHROPIC, "claude-fable-5-2") && model_find(PROV_ANTHROPIC, "claude-sonnet-5-5"));
    m = model_find(PROV_ANTHROPIC, "claude-haiku-4-5-20251001");
    CHECK(m && !strcmp(m->id, "claude-haiku-4-5") && m->context == 200000);
    m = model_find(PROV_ANTHROPIC, "claude-opus-5");
    CHECK(m && !strcmp(m->id, "claude-opus-5") && (m->flags & MF_THINKING_OFF));
    m = model_find(PROV_ANTHROPIC, "claude-opus-4-5");
    CHECK(m && (m->flags & MF_DEPRECATED));
    const ModelCaps* rows[64];
    const u32 n = model_list(PROV_ANTHROPIC, rows, 64);
    CHECK(n >= 17 && !(rows[0]->flags & MF_DEPRECATED) && (rows[n - 1]->flags & MF_DEPRECATED));
    for (u32 i = 0; i < n; ++i) {
        const ModelCaps* r = rows[i];
        CHECKF(r->default_output <= r->max_output && r->price_in > 0 && r->effort_kind == EK_ANTHROPIC, "%s", r->id);
        CHECKF(r->effort_mask & effort_bit(r->effort_default), "%s default effort not in mask", r->id);
    }
}
