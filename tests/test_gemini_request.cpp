// Gemini: golden request fields (path, thinking config, tools), error bodies, paginated model list.
#include "core/json.h"
#include "llm/models.h"
#include "llm/provider.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

u32 llmt_path(const JsonDoc* d, const char* path);

static const char* jstr(const JsonDoc* d, const char* p) { return json_str(d, llmt_path(d, p)); }
static u8 jkind(const JsonDoc* d, const char* p) { return json_kind(d, llmt_path(d, p)); }
static const ProviderAdapter* gem() { return provider_adapter(PROV_GOOGLE); }

static bool build(const Transcript* t, const RequestOpts* o, JsonDoc* d, char* path = nullptr) {
    char local[256];
    Vec<char> body = {};
    bool ok = gem() && gem()->build_request(t, o, path ? path : local, sizeof(local), &body);
    ok = ok && json_parse(d, body.data, body.count);
    vec_free(&body);
    return ok;
}

TEST(test_gemini_request_fields, "gemini: path, system instruction, media, thinking config") {
    Transcript t = {};
    const u32 u = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, u, "describe");
    Part* img = tr_add_part(&t, u, PART_IMAGE);
    img->text = tr_str(&t, "image/webp");
    img->data = tr_str(&t, "UklGRg==");
    Part* pdf = tr_add_part(&t, u, PART_DOCUMENT);
    pdf->data = tr_str(&t, "JVBERi0=");
    tr_add_notice(&t, u, "switched provider");

    RequestOpts o = {};
    o.model = "gemini-4-neon";
    o.effort = EFF_XHIGH;
    o.system_cached = "PRE";
    o.system_rest = "RULES";
    char path[256];
    JsonDoc d = {};
    CHECK(build(&t, &o, &d, path));
    CHECK(!strcmp(path, "/models/gemini-4-neon:streamGenerateContent?alt=sse"));
    CHECK(!strcmp(jstr(&d, "systemInstruction.parts.0.text"), "PRE\n\nRULES"));
    CHECK(!strcmp(jstr(&d, "contents.0.role"), "user") && !strcmp(jstr(&d, "contents.0.parts.0.text"), "describe"));
    CHECK(!strcmp(jstr(&d, "contents.0.parts.1.inlineData.mimeType"), "image/webp") && !strcmp(jstr(&d, "contents.0.parts.1.inlineData.data"), "UklGRg=="));
    CHECK(!strcmp(jstr(&d, "contents.0.parts.2.inlineData.mimeType"), "application/pdf"));
    CHECK(llmt_path(&d, "contents.0.parts.3") == JSON_NONE);       // notice not sent
    CHECK(!strcmp(jstr(&d, "generationConfig.maxOutputTokens"), "65536"));
    CHECK(jkind(&d, "generationConfig.thinkingConfig.includeThoughts") == JSON_TRUE);
    CHECK(!strcmp(jstr(&d, "generationConfig.thinkingConfig.thinkingLevel"), "xhigh"));
    CHECK(llmt_path(&d, "tools") == JSON_NONE);
    json_free(&d);

    o.model = "models/gemini-4-carbon";     // no xhigh on Carbon: snaps to high; "models/" prefix accepted
    o.max_output = 32768;
    CHECK(build(&t, &o, &d, path) && !strcmp(path, "/models/gemini-4-carbon:streamGenerateContent?alt=sse"));
    CHECK(!strcmp(jstr(&d, "generationConfig.thinkingConfig.thinkingLevel"), "high"));
    CHECK(!strcmp(jstr(&d, "generationConfig.maxOutputTokens"), "32768"));
    json_free(&d);

    o.effort = EFF_DEFAULT;
    CHECK(build(&t, &o, &d) && llmt_path(&d, "generationConfig.thinkingConfig.thinkingLevel") == JSON_NONE);
    CHECK(llmt_path(&d, "generationConfig.thinkingConfig.thinkingBudget") == JSON_NONE);
    json_free(&d);

    o.model = "gemini-2.5-flash-lite";      // thinking budget model
    o.effort = EFF_MEDIUM;
    CHECK(build(&t, &o, &d) && !strcmp(jstr(&d, "generationConfig.thinkingConfig.thinkingBudget"), "8192"));
    CHECK(llmt_path(&d, "generationConfig.thinkingConfig.thinkingLevel") == JSON_NONE);
    json_free(&d);
    o.effort = EFF_NONE;
    CHECK(build(&t, &o, &d) && !strcmp(jstr(&d, "generationConfig.thinkingConfig.thinkingBudget"), "0"));
    CHECK(jkind(&d, "generationConfig.thinkingConfig.includeThoughts") == JSON_FALSE);
    json_free(&d);

    Vec<char> body = {};
    const char* bad[] = { "gemini/../x", "a b", "", "x?alt=json" };
    for (const char* m : bad) {
        o.model = m;
        CHECK(!gem()->build_request(&t, &o, path, sizeof(path), &body));
    }
    vec_free(&body);
    tr_free(&t);
}

TEST(test_gemini_request_tools, "gemini: function declarations, google search, tool combination") {
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "go");
    const ToolSpec tools[] = {
        { "grep", "Search files", "{\"type\":\"object\",\"properties\":{\"q\":{\"type\":[\"string\",\"null\"]}},\"additionalProperties\":false,\"$defs\":{}}" },
        { "bad_schema", "", "[1,2]" },
    };
    RequestOpts o = {};
    o.model = "gemini-4-hydrogen";
    o.tools = tools;
    o.tool_count = 2;
    o.flags = REQ_WEB_SEARCH;
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "tools.0.functionDeclarations.0.name"), "grep"));
    CHECK(jkind(&d, "tools.0.functionDeclarations.0.parametersJsonSchema.additionalProperties") == JSON_FALSE);
    CHECK(!strcmp(jstr(&d, "tools.0.functionDeclarations.0.parametersJsonSchema.properties.q.type.1"), "null"));
    CHECK(llmt_path(&d, "tools.0.functionDeclarations.1.description") == JSON_NONE);
    CHECK(!strcmp(jstr(&d, "tools.0.functionDeclarations.1.parametersJsonSchema.type"), "object"));
    CHECK(jkind(&d, "tools.1.googleSearch") == JSON_OBJECT && jkind(&d, "toolConfig.includeServerSideToolInvocations") == JSON_TRUE);
    json_free(&d);

    o.model = "gemini-2.5-flash-lite";      // 2.5 can't combine search with functions: functions win
    CHECK(build(&t, &o, &d) && llmt_path(&d, "tools.1") == JSON_NONE && llmt_path(&d, "toolConfig") == JSON_NONE);
    json_free(&d);
    o.tool_count = 0;
    CHECK(build(&t, &o, &d) && jkind(&d, "tools.0.googleSearch") == JSON_OBJECT && llmt_path(&d, "toolConfig") == JSON_NONE);
    json_free(&d);
    tr_free(&t);
}

TEST(test_gemini_request_history, "gemini: merged roles, foreign parts, sanitized ids, unknown names") {
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "a");
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "b");          // consecutive user messages share one content
    const u32 m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_OPENAI);
    Part* rs = tr_add_part(&t, m, PART_THINKING);               // OpenAI reasoning: dropped
    rs->provider = PROV_OPENAI;
    rs->opaque = tr_str(&t, "enc");
    Part* ws = tr_add_part(&t, m, PART_TOOL_CALL);              // OpenAI web search: dropped
    ws->provider = PROV_OPENAI;
    ws->flags = PF_SERVER_TOOL;
    ws->opaque = tr_str(&t, "{\"type\":\"web_search_call\"}");
    tr_add_tool_call(&t, m, "call:1/x", "read", "not json");
    t.parts.data[t.parts.count - 1].provider = PROV_OPENAI;
    tr_add_tool_call(&t, m, "call_2", "read", "{}");
    t.parts.data[t.parts.count - 1].provider = PROV_OPENAI;
    const u32 r = tr_add_msg(&t, ROLE_USER);
    tr_add_tool_result(&t, r, "call:1/x", "ok", 2, false);
    tr_add_tool_result(&t, r, "nobody", "orphan", 6, false);
    RequestOpts o = {};
    o.model = "gemini-3.6-flash";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "contents.0.parts.1.text"), "b") && !strcmp(jstr(&d, "contents.1.role"), "model"));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.0.functionCall.id"), "call_1_x") && jkind(&d, "contents.1.parts.0.functionCall.args") == JSON_OBJECT);
    CHECK(!strcmp(jstr(&d, "contents.1.parts.0.thoughtSignature"), "skip_thought_signature_validator"));
    CHECK(llmt_path(&d, "contents.1.parts.1.thoughtSignature") == JSON_NONE && llmt_path(&d, "contents.1.parts.2") == JSON_NONE);
    CHECK(!strcmp(jstr(&d, "contents.2.parts.0.functionResponse.id"), "call_1_x") && !strcmp(jstr(&d, "contents.2.parts.0.functionResponse.name"), "read"));
    CHECK(!strcmp(jstr(&d, "contents.2.parts.1.functionResponse.name"), "tool"));
    json_free(&d);
    tr_free(&t);
}

TEST(test_gemini_errors, "gemini: error bodies and retryability") {
    const ProviderAdapter* p = gem();
    char msg[256];
    bool retry = false;
    const char* rl = "{\"error\":{\"code\":429,\"message\":\"Resource has been exhausted (e.g. check quota).\",\"status\":\"RESOURCE_EXHAUSTED\"}}";
    CHECK(p->parse_error(429, rl, (u32)strlen(rl), msg, sizeof(msg), &retry) && retry && strstr(msg, "RESOURCE_EXHAUSTED"));
    const char* prepay = "{\"error\":{\"code\":402,\"message\":\"Your Prepay credit balance is depleted.\",\"status\":\"RESOURCE_EXHAUSTED\"}}";
    CHECK(p->parse_error(402, prepay, (u32)strlen(prepay), msg, sizeof(msg), &retry) && !retry);
    const char* key = "[{\"error\":{\"code\":400,\"message\":\"API key not valid. Please pass a valid API key.\",\"status\":\"INVALID_ARGUMENT\",\"details\":[{\"@type\":\"type.googleapis.com/google.rpc.ErrorInfo\",\"reason\":\"API_KEY_INVALID\"}]}}]";
    CHECK(p->parse_error(400, key, (u32)strlen(key), msg, sizeof(msg), &retry) && !retry && strstr(msg, "API key not valid"));
    const char* un = "{\"error\":{\"code\":503,\"message\":\"The model is overloaded.\",\"status\":\"UNAVAILABLE\"}}";
    CHECK(p->parse_error(503, un, (u32)strlen(un), msg, sizeof(msg), &retry) && retry);
    CHECK(!p->parse_error(500, "oops", 4, msg, sizeof(msg), &retry) && retry && !strcmp(msg, "HTTP 500: oops"));
    const char* html = "\n<!DOCTYPE html><html><title>Error 404 (Not Found)!!1</title>";
    CHECK(!p->parse_error(404, html, (u32)strlen(html), msg, sizeof(msg), &retry) && !retry && strstr(msg, "HTML page"));
}

static bool base_is(const char* configured, const char* want) {
    char out[512];
    return provider_base_url(gem(), configured, out, sizeof(out)) && !strcmp(out, want);
}

TEST(test_gemini_base_url, "gemini: base URL gets the AI Studio / Vertex AI prefix") {
    CHECK(base_is("", "https://generativelanguage.googleapis.com/v1beta"));
    CHECK(base_is("https://generativelanguage.googleapis.com/v1beta/", "https://generativelanguage.googleapis.com/v1beta"));
    CHECK(base_is("https://proxy.example:8443/gemini", "https://proxy.example:8443/gemini/v1beta"));
    CHECK(base_is("http://127.0.0.1:9000", "http://127.0.0.1:9000/v1beta"));
    CHECK(base_is("https://proxy.example/v1", "https://proxy.example/v1"));
    CHECK(base_is("https://aiplatform.us.rep.googleapis.com", "https://aiplatform.us.rep.googleapis.com/v1beta1/publishers/google"));
    CHECK(base_is("https://aiplatform.googleapis.com/", "https://aiplatform.googleapis.com/v1beta1/publishers/google"));
    CHECK(base_is("https://us-central1-aiplatform.googleapis.com", "https://us-central1-aiplatform.googleapis.com/v1beta1/publishers/google"));
    CHECK(base_is("https://europe-west4-aiplatform.googleapis.com/v1/projects/p/locations/europe-west4",
                  "https://europe-west4-aiplatform.googleapis.com/v1/projects/p/locations/europe-west4/publishers/google"));
    CHECK(base_is("https://aiplatform.googleapis.com/v1/publishers/google", "https://aiplatform.googleapis.com/v1/publishers/google"));
    CHECK(base_is("https://notaiplatform.googleapis.com", "https://notaiplatform.googleapis.com/v1beta"));
    CHECK(base_is("https://aiplatform.example.com", "https://aiplatform.example.com/v1beta"));
    char small[24];
    CHECK(!provider_base_url(gem(), "https://aiplatform.googleapis.com", small, sizeof(small)) && !small[0]);
}

TEST(test_gemini_key_probe, "gemini: Vertex AI keys are checked with countTokens, not the model list") {
    const ProviderAdapter* p = gem();
    char path[128];
    const char* body = nullptr;
    const char* vx = "https://aiplatform.googleapis.com/v1beta1/publishers/google";
    CHECK(p->model_probe(vx, "gemini-4-neon", path, sizeof(path), &body));
    CHECK(!strcmp(path, "/models/gemini-4-neon:countTokens") && body && strstr(body, "\"contents\""));
    CHECK(p->model_probe("https://aiplatform.us.rep.googleapis.com:443/v1beta1/publishers/google", "gemini-3.8-flash", path, sizeof(path), &body));
    CHECK(!p->model_probe("https://generativelanguage.googleapis.com/v1beta", "gemini-4-neon", path, sizeof(path), &body));
    CHECK(!p->model_probe("https://aiplatform.example.com/v1beta", "gemini-4-neon", path, sizeof(path), &body));
    CHECK(!p->model_probe(vx, "gemini-4-neon", path, 8, &body));
    CHECK(!p->model_probe(vx, "a/../b?x", path, sizeof(path), &body));

    const char* err = "{\"error\":{\"code\":401,\"message\":\"API keys are not supported by this API. Expected OAuth2 "
                      "access token\",\"status\":\"UNAUTHENTICATED\"}}";
    char msg[400];
    bool retry = true;
    CHECK(p->parse_error(401, err, (u32)strlen(err), msg, sizeof(msg), &retry) && !retry);
    CHECK(strstr(msg, "didn't accept the API key") && strstr(msg, "(UNAUTHENTICATED)"));
}

TEST(test_gemini_models, "gemini: model list pagination, auth headers, model rows") {
    const ProviderAdapter* p = gem();
    CHECK(!strcmp(p->models_path, "/models?pageSize=1000"));
    char path[512];
    u32 len = 0;
    char* json = test_read_file(test_data_path("gemini/models_page1.json", path, sizeof(path)), &len);
    CHECK(json != nullptr);
    Vec<ModelInfo> list = {};
    char next[256];
    CHECK(p->parse_models(json, len, &list, next, sizeof(next)));
    free(json);
    CHECK(list.count == 2 && !strcmp(list.data[0].id, "gemini-4-hydrogen") && !strcmp(list.data[0].name, "Gemini 4 Hydrogen"));
    CHECK(list.data[0].context == 1048576 && list.data[0].max_output == 65536 && !strcmp(list.data[1].id, "gemini-3.8-flash"));
    CHECK(!strcmp(next, "/models?pageSize=1000&pageToken=Ch1t%2Fb2Rl%2BbHM%3D%26x"));
    json = test_read_file(test_data_path("gemini/models_page2.json", path, sizeof(path)), &len);
    CHECK(json && p->parse_models(json, len, &list, next, sizeof(next)) && !next[0]);
    free(json);
    CHECK(list.count == 3 && !strcmp(list.data[2].id, "gemini-2.5-flash-lite"));
    char small[16];
    const char* tok = "{\"models\":[],\"nextPageToken\":\"abc\"}";
    CHECK(p->parse_models(tok, (u32)strlen(tok), &list, small, sizeof(small)) && !small[0]);     // doesn't fit: stop
    list.count = 0;
    const char* vx = "{\"publisherModels\":[{\"name\":\"publishers/google/models/gemini-3.8-flash\"},"
                     "{\"name\":\"publishers/google/models/gemini-embedding-001\"},{\"name\":\"publishers/google/models/imagen-4\"},"
                     "{\"name\":\"publishers/google/models/gemini-2.5-flash-lite\"}],\"nextPageToken\":\"t\"}";
    CHECK(p->parse_models(vx, (u32)strlen(vx), &list, next, sizeof(next)) && list.count == 2);     // Vertex AI shape
    CHECK(!strcmp(list.data[0].id, "gemini-3.8-flash") && !strcmp(list.data[1].id, "gemini-2.5-flash-lite"));
    CHECK(!strcmp(next, "/models?pageSize=1000&pageToken=t"));
    vec_free(&list);

    Vec<char> h = {};
    p->auth_headers("AIza test\r\n", &h);
    CHECK(h.data && !strcmp(h.data, "x-goog-api-key: AIzatest\r\nContent-Type: application/json\r\n"));
    vec_free(&h);

    const ModelCaps* m = model_find(PROV_GOOGLE, "gemini-2.5-flash-lite");
    CHECK(m && m->effort_kind == EK_GEMINI_BUDGET && (m->effort_mask & effort_bit(EFF_NONE)));
    m = model_find(PROV_GOOGLE, "gemini-4-neon");
    CHECK(m && m->effort_kind == EK_GEMINI_LEVEL && (m->effort_mask & effort_bit(EFF_XHIGH)) && m->effort_default == EFF_HIGH);
    m = model_find(PROV_GOOGLE, "gemini-4-argon");
    CHECK(m && (m->flags & MF_DEPRECATED));
}
