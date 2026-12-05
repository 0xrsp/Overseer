// OpenAI Responses: recorded streams (tests/data/openai) → StreamAccum → transcript → replayed request.
#include "core/json.h"
#include "llm/provider.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

bool llmt_replay(const ProviderAdapter* a, const char* name, u32 seed, StreamAccum* acc, u32 limit);
u32 llmt_path(const JsonDoc* d, const char* path);

static const u32 SEEDS[] = { 0, 1, 7, 42, 1234 };
static const u32 ALL = 0xFFFFFFFFu;

static const char* jstr(const JsonDoc* d, const char* p) { return json_str(d, llmt_path(d, p)); }
static u8 jkind(const JsonDoc* d, const char* p) { return json_kind(d, llmt_path(d, p)); }
static const char* btext(const StreamAccum* a, u32 i) { return i < a->count && a->blocks[i].text.data ? a->blocks[i].text.data : ""; }
static const char* bopaque(const StreamAccum* a, u32 i) { return i < a->count && a->blocks[i].opaque.data ? a->blocks[i].opaque.data : ""; }

static const ProviderAdapter* oai() { return provider_adapter(PROV_OPENAI); }

// Builds the request and parses its body into `d`.
static bool build(const Transcript* t, const RequestOpts* o, JsonDoc* d) {
    char path[256];
    Vec<char> body = {};
    bool ok = oai()->build_request(t, o, path, sizeof(path), &body) && !strcmp(path, "/v1/responses");
    ok = ok && json_parse(d, body.data, body.count);
    vec_free(&body);
    return ok;
}

TEST(test_openai_stream_text, "openai: stream text + reasoning summary + encrypted content") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        CHECK(llmt_replay(oai(), "openai/text_reasoning.sse", seed, a, ALL));
        CHECKF(a->count == 2, "seed %u: %u blocks", seed, a->count);
        CHECK(!strcmp(a->model, "gpt-6.2-sol") && !strcmp(a->response_id, "resp_67ccd3a9da748190"));
        CHECK(a->blocks[0].kind == PART_THINKING && !strcmp(a->blocks[0].id, "rs_6876cf02e0bc8192") && !a->blocks[0].open);
        CHECK(!strcmp(btext(a, 0), "**Answering a simple question**\n\nThe capital of France is Paris.\n\n**Keeping it brief**"));
        CHECK(!strcmp(bopaque(a, 0), "gAAAAABo_ENC_rs_6876cf02/+=="));
        CHECK(a->blocks[1].kind == PART_TEXT && !a->blocks[1].open);
        CHECK(!strcmp(btext(a, 1), "The capital of France is Paris \xE2\x80\x94 caf\xC3\xA9 \xF0\x9F\x98\x80."));
        CHECK(!strcmp(bopaque(a, 1), "final_answer"));
        CHECK(a->usage.input == 24 && a->usage.cache_read == 4096 && a->usage.cache_write == 1000);
        CHECK(a->usage.output == 312 && a->usage.reasoning == 256);
        CHECK(a->stop == STOP_END && !a->error && !a->dropped);
        accum_free(a);
    }
    free(a);
}

TEST(test_openai_stream_calls, "openai: parallel function calls with split argument deltas, replay") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        if (seed) accum_free(a);
        CHECK(llmt_replay(oai(), "openai/function_calls.sse", seed, a, ALL));
        CHECKF(a->count == 4, "seed %u: %u blocks", seed, a->count);
        CHECK(a->blocks[0].kind == PART_THINKING && !strcmp(bopaque(a, 0), "gAAAAABo_ENC_fc_reasoning_blob==") && !btext(a, 0)[0]);
        CHECK(!strcmp(btext(a, 1), "I'll check both cities.") && !strcmp(bopaque(a, 1), "commentary"));
        CHECK(a->blocks[2].kind == PART_TOOL_CALL && !strcmp(a->blocks[2].id, "call_unLAR8MvFNptuiZK6K6HCy5k"));
        CHECK(!strcmp(a->blocks[2].name, "get_weather") && !strcmp(btext(a, 2), "{\"location\": \"Paris, France\"}"));
        CHECK(!strcmp(a->blocks[3].id, "call_2nd_Zx9") && !strcmp(btext(a, 3), "{\"location\": \"Bogot\xC3\xA1, Colombia\"}"));
        CHECK(a->stop == STOP_TOOL_USE && a->usage.input == 900 && a->usage.reasoning == 64);
    }
    // commit + tool results → next request
    Transcript t = {};
    const u32 u = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, u, "Weather in Paris and Bogota?");
    CHECK(accum_commit(a, &t, PROV_OPENAI, 1) == 1);
    accum_free(a);
    free(a);
    const u32 r = tr_add_msg(&t, ROLE_USER);
    tr_add_tool_result(&t, r, "call_unLAR8MvFNptuiZK6K6HCy5k", "18C", 3, false);
    tr_add_tool_result(&t, r, "call_2nd_Zx9", "no data", 7, true);
    tr_add_notice(&t, r, "UI only");

    const ToolSpec tools[] = { { "get_weather", "Current weather", "{\"type\":\"object\",\"properties\":{\"location\":{\"type\":\"string\"}}}" } };
    RequestOpts o = {};
    o.model = "gpt-6.2-astra";
    o.effort = EFF_HIGH;
    o.system_cached = "PREAMBLE";
    o.system_rest = "RULES";
    o.tools = tools;
    o.tool_count = 1;
    o.cache_key = "session-1";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "input.0.role"), "developer") && !strcmp(jstr(&d, "input.0.content.0.text"), "PREAMBLE\n\nRULES"));
    CHECK(!strcmp(jstr(&d, "input.1.role"), "user") && !strcmp(jstr(&d, "input.1.content.0.type"), "input_text"));
    CHECK(!strcmp(jstr(&d, "input.2.type"), "reasoning") && !strcmp(jstr(&d, "input.2.id"), "rs_fc_reason"));
    CHECK(!strcmp(jstr(&d, "input.2.encrypted_content"), "gAAAAABo_ENC_fc_reasoning_blob==") && jkind(&d, "input.2.summary") == JSON_ARRAY);
    CHECK(!strcmp(jstr(&d, "input.3.role"), "assistant") && !strcmp(jstr(&d, "input.3.phase"), "commentary"));
    CHECK(!strcmp(jstr(&d, "input.3.content.0.type"), "output_text") && !strcmp(jstr(&d, "input.3.content.0.text"), "I'll check both cities."));
    CHECK(!strcmp(jstr(&d, "input.4.type"), "function_call") && !strcmp(jstr(&d, "input.4.call_id"), "call_unLAR8MvFNptuiZK6K6HCy5k"));
    CHECK(!strcmp(jstr(&d, "input.4.name"), "get_weather") && !strcmp(jstr(&d, "input.4.arguments"), "{\"location\": \"Paris, France\"}"));
    CHECK(!strcmp(jstr(&d, "input.5.call_id"), "call_2nd_Zx9"));
    CHECK(!strcmp(jstr(&d, "input.6.type"), "function_call_output") && !strcmp(jstr(&d, "input.6.output"), "18C"));
    CHECK(!strcmp(jstr(&d, "input.7.call_id"), "call_2nd_Zx9") && !strcmp(jstr(&d, "input.7.output"), "no data"));
    CHECK(llmt_path(&d, "input.8") == JSON_NONE);       // the notice isn't sent
    json_free(&d);
    tr_free(&t);
}

TEST(test_openai_stream_web_search, "openai: web search call kept as a server tool and replayed") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        if (seed) accum_free(a);
        CHECK(llmt_replay(oai(), "openai/web_search.sse", seed, a, ALL));
        CHECKF(a->count == 2, "seed %u: %u blocks", seed, a->count);
        CHECK(a->blocks[0].kind == PART_TOOL_CALL && (a->blocks[0].flags & PF_SERVER_TOOL));
        CHECK(!strcmp(a->blocks[0].name, "web_search") && !strcmp(a->blocks[0].id, "ws_67c9fa0502748190"));
        CHECK(strstr(btext(a, 0), "\"queries\":[\"positive news today\",\"good news December 2026\"]") != nullptr);
        CHECK(a->blocks[1].kind == PART_TEXT && strstr(btext(a, 1), "10,000 trees"));
        CHECK(a->stop == STOP_END);     // server tools don't make it a tool-use stop
    }
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "news?");
    accum_commit(a, &t, PROV_OPENAI, 0);
    accum_free(a);
    free(a);
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "more");
    RequestOpts o = {};
    o.model = "gpt-6.1-terra";
    o.flags = REQ_WEB_SEARCH;
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "input.1.type"), "web_search_call") && !strcmp(jstr(&d, "input.1.id"), "ws_67c9fa0502748190"));
    CHECK(!strcmp(jstr(&d, "input.1.status"), "completed") && !strcmp(jstr(&d, "input.1.action.type"), "search"));
    CHECK(!strcmp(jstr(&d, "input.2.role"), "assistant") && llmt_path(&d, "input.2.phase") == JSON_NONE);
    CHECK(!strcmp(jstr(&d, "tools.0.type"), "web_search") && llmt_path(&d, "tools.1") == JSON_NONE);
    json_free(&d);
    tr_free(&t);
}

TEST(test_openai_stream_endings, "openai: incomplete, failed, error event, cut stream") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        CHECK(llmt_replay(oai(), "openai/incomplete.sse", seed, a, ALL));
        CHECK(a->stop == STOP_MAX_TOKENS && !a->error && a->usage.output == 300);
        CHECK(a->count == 1 && a->blocks[0].open && !strcmp(btext(a, 0), "**Thinking hard**"));     // never closed
        accum_free(a);

        CHECK(llmt_replay(oai(), "openai/failed.sse", seed, a, ALL));
        CHECK(a->error && a->retryable && a->stop == STOP_ERROR && strstr(a->error_msg, "server_error"));
        CHECK(a->count == 1 && !strcmp(btext(a, 0), "Partial ans"));
        accum_free(a);

        CHECK(llmt_replay(oai(), "openai/error_event.sse", seed, a, ALL));
        CHECK(a->error && a->retryable && strstr(a->error_msg, "Rate limit reached") && strstr(a->error_msg, "rate_limit_exceeded"));
        accum_free(a);

        CHECK(llmt_replay(oai(), "openai/text_reasoning.sse", seed, a, 3000));
        CHECK(a->error && a->retryable && a->stop == STOP_ERROR && a->started);
        accum_free(a);
    }
    free(a);
}

TEST(test_openai_stream_garbage, "openai: malformed stream data degrades") {
    const ProviderAdapter* p = oai();
    void* st = calloc(1, p->stream_state_size);
    p->stream_init(st);
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    accum_init(a);
    StreamSink sink = accum_sink(a);
    const char* datas[] = {
        "not json", "[DONE]", "{\"type\":\"response.output_text.delta\",\"output_index\":99999999999,\"delta\":\"x\"}",
        "{\"type\":\"response.output_text.delta\",\"output_index\":-1,\"delta\":\"x\"}",
        "{\"type\":\"response.output_text.delta\",\"output_index\":0,\"content_index\":5000,\"delta\":7}",
        "{\"type\":\"response.output_item.done\",\"output_index\":0,\"item\":{\"type\":\"message\",\"content\":\"nope\"}}",
        "{\"type\":\"response.function_call_arguments.delta\",\"output_index\":3,\"delta\":\"{}\"}",
        "{\"type\":\"response.output_item.done\",\"output_index\":1,\"item\":{\"type\":\"function_call\"}}",
        "{\"type\":\"response.completed\",\"response\":{\"usage\":{\"input_tokens\":1,\"input_tokens_details\":{\"cached_tokens\":5}}}}",
    };
    for (const char* s : datas) {
        SseEvent ev = { "", s, (u32)strlen(s), "" };
        p->stream_sse(st, &ev, &sink);
    }
    p->stream_end(st, &sink);
    CHECK(a->stop == STOP_TOOL_USE && !a->error && a->usage.input == 0);   // cached > total clamps to 0
    CHECK(a->count == 1 && a->blocks[0].kind == PART_TOOL_CALL && !strcmp(btext(a, 0), "{}"));
    accum_free(a);

    // error events: fields nested under "error", or no message at all (the raw event is shown instead)
    const struct { const char* data; const char* want; } errs[] = {
        { "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"code\":\"subscription_sharing_unsupported_capability\","
          "\"message\":\"Unsupported tool\",\"param\":\"tools[0]\"}}", "Unsupported tool (subscription_sharing_unsupported_capability)" },
        { "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\"}}", "invalid_request_error" },
        { "{\"type\":\"error\",\"sequence_number\":2}", "OpenAI error without a message: {\"type\":\"error\",\"sequence_number\":2}" },
        { "{\"type\":\"response.failed\",\"response\":{\"status\":\"failed\",\"error\":null}}", "OpenAI error without a message: {" },
    };
    for (const auto& e : errs) {
        p->stream_free(st);
        p->stream_init(st);
        accum_init(a);
        SseEvent ev = { "", e.data, (u32)strlen(e.data), "" };
        p->stream_sse(st, &ev, &sink);
        CHECK(a->error && !strncmp(a->error_msg, e.want, strlen(e.want)));
        accum_free(a);
    }
    accum_init(a);
    p->stream_free(st);
    free(st);
    accum_free(a);
    free(a);
}
