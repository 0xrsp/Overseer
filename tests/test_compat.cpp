// OpenAI-compatible chat completions adapter: request body, recorded streams (tests/data/compat/*.sse), errors,
// model list.
#include "core/json.h"
#include "llm/provider.h"
#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

const ProviderAdapter* adapter() { return provider_adapter(PROV_COMPAT); }

struct Feed {
    void* state;
    StreamSink sink;
};

void on_sse(void* user, const SseEvent* ev) {
    Feed* f = (Feed*)user;
    adapter()->stream_sse(f->state, ev, &f->sink);
}

bool run_fixture(const char* name, u32 seed, StreamAccum* acc) {
    char path[512];
    u32 len = 0;
    char* bytes = test_read_file(test_data_path(name, path, sizeof(path)), &len);
    CHECKF(bytes, "missing fixture %s", path);
    if (!bytes) return false;
    accum_init(acc);
    Feed f = { calloc(1, adapter()->stream_state_size), accum_sink(acc) };
    adapter()->stream_init(f.state);
    SseParser p;
    sse_init(&p);
    u32 x = seed * 2654435761u + 7;
    for (u32 i = 0; i < len;) {
        x = x * 1664525u + 1013904223u;
        u32 n = 1 + (x >> 24) % 61;
        if (n > len - i) n = len - i;
        sse_feed(&p, bytes + i, n, on_sse, &f);
        i += n;
    }
    sse_finish(&p, on_sse, &f);
    adapter()->stream_end(f.state, &f.sink);
    adapter()->stream_free(f.state);
    free(f.state);
    sse_free(&p);
    free(bytes);
    return true;
}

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

}  // namespace

TEST(test_compat_request, "compat: chat completions request body") {
    Transcript t = {};
    u32 m = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, m, "Look at this");
    {
        const u32 mt = tr_str(&t, "image/png"), data = tr_str(&t, "iVBORw0=");
        Part* p = tr_add_part(&t, m, PART_IMAGE);
        p->text = mt;
        p->data = data;
    }
    m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    {
        const u32 txt = tr_str(&t, "secret reasoning"), sig = tr_str(&t, "SIG");
        Part* p = tr_add_part(&t, m, PART_THINKING);
        p->provider = PROV_ANTHROPIC;
        p->text = txt;
        p->opaque = sig;
    }
    tr_add_tool_call(&t, m, "toolu_1", "read", "{\"path\":\"a.txt\"}");
    {
        const u32 raw = tr_str(&t, "{\"type\":\"server_tool_use\"}");
        Part* p = tr_add_part(&t, m, PART_TOOL_CALL);           // provider server tool: never sent
        p->flags = PF_SERVER_TOOL;
        p->provider = PROV_ANTHROPIC;
        p->opaque = raw;
    }
    m = tr_add_msg(&t, ROLE_USER);
    tr_add_tool_result(&t, m, "toolu_1", "file body", 9, false);
    tr_add_text(&t, m, "and now?");
    m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_COMPAT);
    tr_add_text(&t, m, "Done.");

    const ToolSpec tools[] = { { "read", "Read a file", "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}" } };
    RequestOpts o = {};
    o.model = "qwen3:32b";
    o.effort = EFF_LOW;
    o.max_output = 8192;
    o.system_cached = "Preamble.";
    o.system_rest = "Rules.";
    o.tools = tools;
    o.tool_count = 1;
    char path[64];
    Vec<char> body = {};
    JsonDoc d = {};
    CHECK(adapter()->build_request(&t, &o, path, sizeof(path), &body));
    CHECK(!strcmp(path, "/v1/chat/completions"));
    if (json_parse(&d, body.data, body.count)) {
        CHECK(!strcmp(jstr(&d, "model"), "qwen3:32b") && json_kind(&d, jpath(&d, "stream")) == JSON_TRUE);
        CHECK(json_kind(&d, jpath(&d, "stream_options.include_usage")) == JSON_TRUE);
        CHECK(!strcmp(jstr(&d, "max_tokens"), "8192") && !strcmp(jstr(&d, "reasoning_effort"), "low"));
        CHECK(!strcmp(jstr(&d, "tools.0.type"), "function") && !strcmp(jstr(&d, "tools.0.function.name"), "read"));
        CHECK(!strcmp(jstr(&d, "tools.0.function.parameters.properties.path.type"), "string"));
        CHECKF(jcount(&d, "messages") == 6, "%u messages", jcount(&d, "messages"));
        CHECK(!strcmp(jstr(&d, "messages.0.role"), "system") && !strcmp(jstr(&d, "messages.0.content"), "Preamble.\n\nRules."));
        CHECK(!strcmp(jstr(&d, "messages.1.role"), "user") && jcount(&d, "messages.1.content") == 2);
        CHECK(!strcmp(jstr(&d, "messages.1.content.1.image_url.url"), "data:image/png;base64,iVBORw0="));
        CHECK(!strcmp(jstr(&d, "messages.2.role"), "assistant") && json_kind(&d, jpath(&d, "messages.2.content")) == JSON_NULL);
        CHECK(jcount(&d, "messages.2.tool_calls") == 1 && !strcmp(jstr(&d, "messages.2.tool_calls.0.id"), "toolu_1"));
        CHECK(!strcmp(jstr(&d, "messages.2.tool_calls.0.function.arguments"), "{\"path\":\"a.txt\"}"));
        CHECK(!strcmp(jstr(&d, "messages.3.role"), "tool") && !strcmp(jstr(&d, "messages.3.tool_call_id"), "toolu_1"));
        CHECK(!strcmp(jstr(&d, "messages.3.content"), "file body"));
        CHECK(!strcmp(jstr(&d, "messages.4.role"), "user") && !strcmp(jstr(&d, "messages.4.content"), "and now?"));
        CHECK(!strcmp(jstr(&d, "messages.5.content"), "Done."));
        CHECK(!strstr(body.data, "secret reasoning") && !strstr(body.data, "server_tool_use"));
    }
    o.effort = EFF_DEFAULT;
    o.max_output = 0;
    o.system_cached = o.system_rest = nullptr;
    body.count = 0;
    CHECK(adapter()->build_request(&t, &o, path, sizeof(path), &body));
    if (json_parse(&d, body.data, body.count)) {
        CHECK(!jhas(&d, "reasoning_effort") && !jhas(&d, "max_tokens") && !strcmp(jstr(&d, "messages.0.role"), "user"));
    }
    vec_free(&body);
    json_free(&d);
    tr_free(&t);
}

TEST(test_compat_stream_reasoning, "compat: reasoning + text stream, usage, [DONE]") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed = 0; seed < 6; ++seed) {
        if (!run_fixture("compat/reasoning.sse", seed, acc)) break;
        CHECK(acc->started && !acc->error && acc->stop == STOP_END && !strcmp(acc->model, "qwen3:32b"));
        CHECK(!strcmp(acc->response_id, "chatcmpl-7a1") && acc->count == 2);
        CHECK(acc->blocks[0].kind == PART_THINKING && !strcmp(acc->blocks[0].text.data, "The user wants a greeting. Keep it short."));
        CHECK(acc->blocks[1].kind == PART_TEXT && !strcmp(acc->blocks[1].text.data, "Hello there!"));
        CHECK(!acc->blocks[0].open && !acc->blocks[1].open);
        CHECK(acc->usage.input == 20 && acc->usage.cache_read == 100 && acc->usage.output == 30 && acc->usage.reasoning == 12);
        accum_free(acc);
    }
    free(acc);
}

TEST(test_compat_stream_tools, "compat: index-keyed tool call deltas") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed = 0; seed < 6; ++seed) {
        if (!run_fixture("compat/tools.sse", seed, acc)) break;
        CHECK(acc->stop == STOP_TOOL_USE && acc->count == 4);
        CHECK(acc->blocks[0].kind == PART_THINKING && !strcmp(acc->blocks[0].text.data, "Need to read two files."));
        CHECK(acc->blocks[1].kind == PART_TEXT && !strcmp(acc->blocks[1].text.data, "Reading both."));
        CHECK(acc->blocks[2].kind == PART_TOOL_CALL && !strcmp(acc->blocks[2].id, "call_abc") && !strcmp(acc->blocks[2].name, "read"));
        CHECK(!strcmp(acc->blocks[2].text.data, "{\"path\":\"a.txt\"}"));
        CHECK(!strcmp(acc->blocks[3].id, "call_1") && !strcmp(acc->blocks[3].text.data, "{\"path\":\"b.txt\"}"));
        CHECK(acc->usage.input == 800 && acc->usage.output == 64);
        if (seed == 0) {        // committed calls replay as tool_calls
            Transcript t = {};
            tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "read a and b");
            accum_commit(acc, &t, PROV_COMPAT, 0);
            RequestOpts o = {};
            o.model = "gpt-oss:20b";
            o.effort = EFF_DEFAULT;
            char path[64];
            Vec<char> body = {};
            JsonDoc d = {};
            if (adapter()->build_request(&t, &o, path, sizeof(path), &body) && json_parse(&d, body.data, body.count)) {
                CHECK(!strcmp(jstr(&d, "messages.1.content"), "Reading both.") && jcount(&d, "messages.1.tool_calls") == 2);
                CHECK(!strcmp(jstr(&d, "messages.1.tool_calls.1.function.arguments"), "{\"path\":\"b.txt\"}"));
            }
            vec_free(&body);
            json_free(&d);
            tr_free(&t);
        }
        accum_free(acc);
    }
    free(acc);
}

TEST(test_compat_stream_errors, "compat: truncated stream and error chunk") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    if (run_fixture("compat/truncated.sse", 4, acc)) {
        CHECK(acc->error && acc->retryable && !strcmp(acc->error_msg, "stream ended early"));
        CHECK(acc->count == 1 && !strcmp(acc->blocks[0].text.data, "Partial") && acc->blocks[0].open);
        accum_free(acc);
    }
    accum_init(acc);
    StreamSink sink = accum_sink(acc);
    void* st = calloc(1, adapter()->stream_state_size);
    adapter()->stream_init(st);
    const char* events[] = { "garbage", "{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":9999,\"function\":{}}]}}]}",
                             "{\"error\":{\"message\":\"model 'x' not found\"}}", "{\"choices\":[{\"delta\":{\"content\":\"late\"}}]}" };
    for (const char* s : events) {
        SseEvent ev = { "", s, (u32)strlen(s), "" };
        adapter()->stream_sse(st, &ev, &sink);
    }
    adapter()->stream_end(st, &sink);
    CHECK(acc->error && !acc->retryable && !strcmp(acc->error_msg, "model 'x' not found") && acc->count == 0);
    adapter()->stream_free(st);
    free(st);
    accum_free(acc);
    free(acc);
}

TEST(test_compat_errors_models, "compat: error bodies, auth, model list") {
    const ProviderAdapter* a = adapter();
    CHECK(!strcmp(a->default_base_url, "http://localhost:11434") && !strcmp(a->models_path, "/v1/models"));
    char msg[256];
    bool retry = true;
    const char* e1 = "{\"error\":{\"message\":\"model \\\"x\\\" not found\",\"type\":\"api_error\"}}";
    CHECK(a->parse_error(404, e1, (u32)strlen(e1), msg, sizeof(msg), &retry) && !retry && !strcmp(msg, "model \"x\" not found"));
    const char* e2 = "{\"error\":\"rate limited\"}";
    CHECK(a->parse_error(429, e2, (u32)strlen(e2), msg, sizeof(msg), &retry) && retry && !strcmp(msg, "rate limited"));
    const char* e3 = "Internal Server Error\n";
    CHECK(a->parse_error(500, e3, (u32)strlen(e3), msg, sizeof(msg), &retry) && retry && !strcmp(msg, "HTTP 500: Internal Server Error "));
    CHECK(!a->parse_error(503, "", 0, msg, sizeof(msg), &retry) && retry && !strcmp(msg, "HTTP 503"));

    Vec<char> h = {};
    a->auth_headers("", &h);
    vec_push(&h, (char)0);
    CHECK(!strstr(h.data, "Authorization") && strstr(h.data, "content-type: application/json\r\n"));
    h.count = 0;
    a->auth_headers("sk-or-123", &h);
    vec_push(&h, (char)0);
    CHECK(strstr(h.data, "Authorization: Bearer sk-or-123\r\n") != nullptr);
    vec_free(&h);

    const char* models = "{\"object\":\"list\",\"data\":[{\"id\":\"qwen3:32b\",\"object\":\"model\",\"owned_by\":\"library\"},{\"id\":\"llama4\"},{\"object\":\"model\"}]}";
    Vec<ModelInfo> list = {};
    char next[64] = "x";
    CHECK(a->parse_models(models, (u32)strlen(models), &list, next, sizeof(next)));
    CHECK(list.count == 2 && !strcmp(list.data[0].id, "qwen3:32b") && !strcmp(list.data[1].name, "llama4") && next[0] == 0);
    CHECK(!a->parse_models("[]", 2, &list, next, sizeof(next)));
    vec_free(&list);
}
