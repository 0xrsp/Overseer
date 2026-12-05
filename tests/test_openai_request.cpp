// OpenAI Responses: golden request fields, error bodies, model list.
#include "zc/json.h"
#include "llm/models.h"
#include "llm/provider.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

u32 llmt_path(const JsonDoc* d, const char* path);

static const char* jstr(const JsonDoc* d, const char* p) { return json_str(d, llmt_path(d, p)); }
static u8 jkind(const JsonDoc* d, const char* p) { return json_kind(d, llmt_path(d, p)); }
static const ProviderAdapter* oai() { return provider_adapter(PROV_OPENAI); }

static bool build(const Transcript* t, const RequestOpts* o, JsonDoc* d) {
    char path[256];
    Vec<char> body = {};
    bool ok = oai() && oai()->build_request(t, o, path, sizeof(path), &body);
    ok = ok && json_parse(d, body.data, body.count);
    vec_free(&body);
    return ok;
}

TEST(test_openai_request_fields, "openai: request top-level fields, effort mapping, tools") {
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "hi");
    const ToolSpec tools[] = {
        { "read", "Read a file", "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"]}" },
        { "broken", nullptr, "{not json" },
    };
    RequestOpts o = {};
    o.model = "gpt-6.2-sol";
    o.effort = EFF_NONE;                // not accepted by GPT-6.2 Sol: snaps to low
    o.tools = tools;
    o.tool_count = 2;
    o.flags = REQ_WEB_SEARCH;
    o.cache_key = "sess-42";
    o.system_cached = "only cached";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "model"), "gpt-6.2-sol") && jkind(&d, "stream") == JSON_TRUE && jkind(&d, "store") == JSON_FALSE);
    CHECK(!strcmp(jstr(&d, "include.0"), "reasoning.encrypted_content"));
    CHECK(!strcmp(jstr(&d, "reasoning.effort"), "low") && !strcmp(jstr(&d, "reasoning.summary"), "auto"));
    CHECK(!strcmp(jstr(&d, "max_output_tokens"), "64000") && !strcmp(jstr(&d, "prompt_cache_key"), "sess-42"));
    CHECK(llmt_path(&d, "instructions") == JSON_NONE);
    CHECK(!strcmp(jstr(&d, "input.0.role"), "developer") && !strcmp(jstr(&d, "input.0.content.0.text"), "only cached"));
    CHECK(!strcmp(jstr(&d, "tools.0.type"), "function") && !strcmp(jstr(&d, "tools.0.name"), "read"));
    CHECK(!strcmp(jstr(&d, "tools.0.parameters.required.0"), "path") && jkind(&d, "tools.0.strict") == JSON_FALSE);
    CHECK(!strcmp(jstr(&d, "tools.1.name"), "broken") && !strcmp(jstr(&d, "tools.1.parameters.type"), "object"));
    CHECK(!strcmp(jstr(&d, "tools.2.type"), "web_search"));
    json_free(&d);

    o.system_rest = "project rules";
    o.system_dynamic = "date: today";
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "input.0.content.0.text"), "only cached\n\nproject rules\n\ndate: today"));
    json_free(&d);
    o.system_rest = o.system_dynamic = nullptr;

    o.effort = EFF_DEFAULT;             // parameter left out, summaries still on
    o.max_output = 5;                   // API minimum is 16
    o.flags = REQ_NO_CACHE;
    o.tool_count = 0;
    CHECK(build(&t, &o, &d));
    CHECK(llmt_path(&d, "reasoning.effort") == JSON_NONE && !strcmp(jstr(&d, "reasoning.summary"), "auto"));
    CHECK(!strcmp(jstr(&d, "max_output_tokens"), "16") && llmt_path(&d, "prompt_cache_key") == JSON_NONE);
    CHECK(llmt_path(&d, "tools") == JSON_NONE);
    json_free(&d);

    o.model = "gpt-4.1";                // not a reasoning model: no reasoning / include
    o.effort = EFF_HIGH;
    CHECK(build(&t, &o, &d));
    CHECK(llmt_path(&d, "reasoning") == JSON_NONE && llmt_path(&d, "include") == JSON_NONE);
    json_free(&d);

    o.model = "gpt-6.2-astra";
    o.effort = EFF_MAX;
    CHECK(build(&t, &o, &d) && !strcmp(jstr(&d, "reasoning.effort"), "max"));
    json_free(&d);

    o.model = nullptr;
    char path[128];
    Vec<char> body = {};
    CHECK(!oai()->build_request(&t, &o, path, sizeof(path), &body) && strstr(path, "model"));
    vec_free(&body);
    tr_free(&t);
}

TEST(test_openai_request_items, "openai: user media, foreign thinking dropped, ids sanitized") {
    Transcript t = {};
    const u32 u = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, u, "look");
    Part* img = tr_add_part(&t, u, PART_IMAGE);
    img->text = tr_str(&t, "image/jpeg");
    img->data = tr_str(&t, "QUJD");
    Part* pdf = tr_add_part(&t, u, PART_DOCUMENT);
    pdf->text = tr_str(&t, "application/pdf");
    pdf->data = tr_str(&t, "JVBERi0=");
    pdf->name = tr_str(&t, "spec.pdf");

    const u32 a = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    Part* th = tr_add_part(&t, a, PART_THINKING);
    th->provider = PROV_ANTHROPIC;
    th->text = tr_str(&t, "anthropic thoughts");
    th->opaque = tr_str(&t, "anthropic-signature");
    Part* srv = tr_add_part(&t, a, PART_TOOL_CALL);           // Anthropic web search: never replayed here
    srv->provider = PROV_ANTHROPIC;
    srv->flags = PF_SERVER_TOOL;
    srv->id = tr_str(&t, "srvtoolu_1");
    srv->name = tr_str(&t, "web_search");
    srv->opaque = tr_str(&t, "{\"type\":\"server_tool_use\"}");
    tr_add_text(&t, a, "Let me read it.");
    tr_add_tool_call(&t, a, "toolu_01:A/b", "read", "{\"path\":\"a\"}");
    t.parts.data[t.parts.count - 1].provider = PROV_ANTHROPIC;
    const u32 r = tr_add_msg(&t, ROLE_USER);
    tr_add_tool_result(&t, r, "toolu_01:A/b", "contents", 8, false);
    tr_add_text(&t, r, "thanks");

    RequestOpts o = {};
    o.model = "gpt-6-luna";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "input.0.role"), "user") && !strcmp(jstr(&d, "input.0.content.0.text"), "look"));
    CHECK(!strcmp(jstr(&d, "input.0.content.1.type"), "input_image") && !strcmp(jstr(&d, "input.0.content.1.image_url"), "data:image/jpeg;base64,QUJD"));
    CHECK(!strcmp(jstr(&d, "input.0.content.2.type"), "input_file") && !strcmp(jstr(&d, "input.0.content.2.filename"), "spec.pdf"));
    CHECK(!strcmp(jstr(&d, "input.0.content.2.file_data"), "data:application/pdf;base64,JVBERi0="));
    // foreign thinking and server tools skipped; foreign text has no phase
    CHECK(!strcmp(jstr(&d, "input.1.role"), "assistant") && llmt_path(&d, "input.1.phase") == JSON_NONE);
    CHECK(!strcmp(jstr(&d, "input.2.type"), "function_call") && !strcmp(jstr(&d, "input.2.call_id"), "toolu_01_A_b"));
    CHECK(!strcmp(jstr(&d, "input.3.type"), "function_call_output") && !strcmp(jstr(&d, "input.3.call_id"), "toolu_01_A_b"));
    CHECK(!strcmp(jstr(&d, "input.4.role"), "user") && !strcmp(jstr(&d, "input.4.content.0.text"), "thanks"));
    CHECK(llmt_path(&d, "input.5") == JSON_NONE);
    json_free(&d);
    tr_free(&t);
}

TEST(test_openai_errors, "openai: error bodies and retryability") {
    const ProviderAdapter* p = oai();
    char msg[256];
    bool retry = false;
    const char* quota = "{\"error\":{\"message\":\"You exceeded your current quota.\",\"type\":\"insufficient_quota\",\"param\":null,\"code\":\"insufficient_quota\"}}";
    CHECK(p->parse_error(429, quota, (u32)strlen(quota), msg, sizeof(msg), &retry) && !retry);
    CHECK(strstr(msg, "exceeded your current quota") && strstr(msg, "insufficient_quota"));
    const char* rate = "{\"error\":{\"message\":\"Rate limit reached\",\"type\":\"requests\",\"code\":\"rate_limit_exceeded\"}}";
    CHECK(p->parse_error(429, rate, (u32)strlen(rate), msg, sizeof(msg), &retry) && retry);
    const char* bad = "{\"error\":{\"message\":\"Invalid value for 'reasoning.effort'\",\"type\":\"invalid_request_error\",\"param\":\"reasoning.effort\",\"code\":null}}";
    CHECK(p->parse_error(400, bad, (u32)strlen(bad), msg, sizeof(msg), &retry) && !retry && strstr(msg, "invalid_request_error"));
    const char* html = "<html>\r\n<body>Bad gateway</body></html>";
    CHECK(!p->parse_error(502, html, (u32)strlen(html), msg, sizeof(msg), &retry) && retry && !strncmp(msg, "HTTP 502: <html>", 16));
    CHECK(!p->parse_error(503, nullptr, 0, msg, sizeof(msg), &retry) && retry && !strcmp(msg, "HTTP 503"));
    const char* empty = "{\"error\":{\"message\":\"\",\"code\":null,\"param\":\"input\"}}";     // raw body, not a bare label
    CHECK(!p->parse_error(400, empty, (u32)strlen(empty), msg, sizeof(msg), &retry) && !strncmp(msg, "HTTP 400: {", 11) &&
          strstr(msg, "\"param\":\"input\""));
    const char* code_only = "{\"error\":{\"code\":\"model_not_found\"}}";
    CHECK(p->parse_error(404, code_only, (u32)strlen(code_only), msg, sizeof(msg), &retry) && !strcmp(msg, "model_not_found (HTTP 404)"));
    const char* str = "{\"error\":\"Unsupported model\"}";
    CHECK(p->parse_error(400, str, (u32)strlen(str), msg, sizeof(msg), &retry) && !strcmp(msg, "Unsupported model (HTTP 400)"));
    char tiny[8];
    CHECK(p->parse_error(429, quota, (u32)strlen(quota), tiny, sizeof(tiny), &retry) && strlen(tiny) == 7);
}

TEST(test_openai_models_and_headers, "openai: model list, auth headers") {
    const ProviderAdapter* p = oai();
    char path[512];
    u32 len = 0;
    char* json = test_read_file(test_data_path("openai/models.json", path, sizeof(path)), &len);
    CHECK(json != nullptr);
    Vec<ModelInfo> list = {};
    char next[64] = "stale";
    CHECK(p->parse_models(json, len, &list, next, sizeof(next)) && !next[0]);
    CHECK(list.count == 4 && !strcmp(list.data[0].id, "gpt-6.2-astra") && !strcmp(list.data[3].id, "ft:gpt-6-luna:acme::abc123"));
    CHECK(!p->parse_models("{\"data\":", 8, &list, next, sizeof(next)));
    vec_free(&list);
    free(json);

    Vec<char> h = {};
    p->auth_headers(" sk-test\r\nX-Evil: 1 ", &h);
    CHECK(h.data && !strcmp(h.data, "Authorization: Bearer sk-testX-Evil:1\r\nContent-Type: application/json\r\n"));
    vec_free(&h);
    CHECK(!strcmp(p->models_path, "/v1/models") && !strcmp(p->default_base_url, "https://api.openai.com"));

    // model rows: snapshots resolve to their family row
    const ModelCaps* m = model_find(PROV_OPENAI, "gpt-5.5-2026-04-23");
    CHECK(m && !strcmp(m->id, "gpt-5.5") && m->effort_kind == EK_OPENAI && (m->flags & MF_APPLY_PATCH));
    m = model_find(PROV_OPENAI, "gpt-6.2-astra");
    CHECK(m && (m->flags & MF_PRO_MODE) && !(m->effort_mask & effort_bit(EFF_NONE)) && (m->effort_mask & effort_bit(EFF_MAX)));
}
