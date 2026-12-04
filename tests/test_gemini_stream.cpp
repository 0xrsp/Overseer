// Gemini streamGenerateContent: recorded streams (tests/data/gemini) → StreamAccum → transcript → replayed request.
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
static const ProviderAdapter* gem() { return provider_adapter(PROV_GOOGLE); }

static bool build(const Transcript* t, const RequestOpts* o, JsonDoc* d) {
    char path[256];
    Vec<char> body = {};
    bool ok = gem()->build_request(t, o, path, sizeof(path), &body);
    ok = ok && json_parse(d, body.data, body.count);
    vec_free(&body);
    return ok;
}

TEST(test_gemini_stream_text, "gemini: thoughts + text across chunks, signed last part, usage") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        if (seed) accum_free(a);
        CHECK(llmt_replay(gem(), "gemini/text_thoughts.sse", seed, a, ALL));
        CHECKF(a->count == 3, "seed %u: %u blocks", seed, a->count);
        CHECK(!strcmp(a->model, "gemini-4-hydrogen") && !strcmp(a->response_id, "mJAwab2KO5SJz7IP3ZbBiAs"));
        CHECK(a->blocks[0].kind == PART_THINKING && !strcmp(btext(a, 0), "**Listing primes**\nI'll add the first 50 primes and check the total."));
        CHECK(a->blocks[1].kind == PART_TEXT && !strcmp(btext(a, 1), "The sum of the first 50 prime numbers is **5117** \xE2\x80\x94 \xC3\xBC."));
        CHECK(!bopaque(a, 1)[0]);
        CHECK(a->blocks[2].kind == PART_TEXT && !btext(a, 2)[0] && !strcmp(bopaque(a, 2), "Cs4BAVSoXO8i2Y+/lastPartSig=="));
        CHECK(!a->blocks[0].open && !a->blocks[1].open && !a->blocks[2].open);
        CHECK(a->usage.input == 14 && a->usage.cache_read == 4096 && a->usage.output == 81 && a->usage.reasoning == 66);
        CHECK(a->stop == STOP_END && !a->error);
    }
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "Sum of the first 50 primes?");
    accum_commit(a, &t, PROV_GOOGLE, 0);
    accum_free(a);
    free(a);
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "Thanks");
    RequestOpts o = {};
    o.model = "gemini-4-hydrogen";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "contents.1.role"), "model"));
    CHECK(jkind(&d, "contents.1.parts.0.thought") == JSON_TRUE && strstr(jstr(&d, "contents.1.parts.0.text"), "Listing primes"));
    CHECK(llmt_path(&d, "contents.1.parts.0.thoughtSignature") == JSON_NONE);
    CHECK(llmt_path(&d, "contents.1.parts.1.thought") == JSON_NONE && strstr(jstr(&d, "contents.1.parts.1.text"), "5117"));
    CHECK(llmt_path(&d, "contents.1.parts.2.text") != JSON_NONE && !jstr(&d, "contents.1.parts.2.text")[0]);
    CHECK(!strcmp(jstr(&d, "contents.1.parts.2.thoughtSignature"), "Cs4BAVSoXO8i2Y+/lastPartSig=="));
    CHECK(!strcmp(jstr(&d, "contents.2.role"), "user") && llmt_path(&d, "contents.3") == JSON_NONE);
    json_free(&d);
    tr_free(&t);
}

TEST(test_gemini_stream_calls, "gemini: parallel function calls, signatures, functionResponse names") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        if (seed) accum_free(a);
        CHECK(llmt_replay(gem(), "gemini/function_calls.sse", seed, a, ALL));
        CHECKF(a->count == 3, "seed %u: %u blocks", seed, a->count);
        CHECK(a->blocks[0].kind == PART_THINKING && !a->blocks[0].open);
        CHECK(a->blocks[1].kind == PART_TOOL_CALL && !strcmp(a->blocks[1].id, "8fz1q2xw") && !strcmp(a->blocks[1].name, "get_current_temperature"));
        CHECK(!strcmp(bopaque(a, 1), "<Signature_A>+/="));
        CHECK(!strcmp(a->blocks[2].id, "k3m9p0vv") && !bopaque(a, 2)[0] && !strcmp(btext(a, 2), "{\"location\":\"London\"}"));
        CHECK(a->stop == STOP_TOOL_USE);
        JsonDoc args = {};
        CHECK(json_parse(&args, btext(a, 1), (u32)strlen(btext(a, 1))));
        CHECK(!strcmp(jstr(&args, "location"), "Paris") && !strcmp(jstr(&args, "units.system"), "metric"));
        CHECK(!strcmp(jstr(&args, "days.2"), "-3e2") && !strcmp(jstr(&args, "note"), "caf\xC3\xA9 \"quoted\""));
        CHECK(jkind(&args, "ok") == JSON_TRUE && jkind(&args, "none") == JSON_NULL);
        json_free(&args);
    }
    // history: an Anthropic turn (thinking + call) before the Gemini one
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "Weather in Paris?");
    const u32 an = tr_add_msg(&t, ROLE_ASSISTANT, PROV_ANTHROPIC);
    Part* th = tr_add_part(&t, an, PART_THINKING);
    th->provider = PROV_ANTHROPIC;
    th->text = tr_str(&t, "claude thinking");
    th->opaque = tr_str(&t, "claude-sig");
    tr_add_tool_call(&t, an, "toolu_01", "lookup", "{\"q\":\"paris\"}");
    t.parts.data[t.parts.count - 1].provider = PROV_ANTHROPIC;
    tr_add_tool_result(&t, tr_add_msg(&t, ROLE_USER), "toolu_01", "found", 5, false);
    accum_commit(a, &t, PROV_GOOGLE, 0);
    accum_free(a);
    free(a);
    const u32 r = tr_add_msg(&t, ROLE_USER);
    tr_add_tool_result(&t, r, "8fz1q2xw", "15C", 3, false);
    tr_add_tool_result(&t, r, "k3m9p0vv", "timeout", 7, true);

    RequestOpts o = {};
    o.model = "gemini-3.8-flash";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    // Anthropic turn: thinking dropped, call kept with the dummy signature (first call of the step)
    CHECK(!strcmp(jstr(&d, "contents.1.role"), "model") && !strcmp(jstr(&d, "contents.1.parts.0.functionCall.name"), "lookup"));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.0.thoughtSignature"), "skip_thought_signature_validator"));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.0.functionCall.id"), "toolu_01") && llmt_path(&d, "contents.1.parts.1") == JSON_NONE);
    CHECK(!strcmp(jstr(&d, "contents.2.parts.0.functionResponse.name"), "lookup"));
    CHECK(!strcmp(jstr(&d, "contents.2.parts.0.functionResponse.response.output"), "found"));
    // Gemini turn: thought part, signed first call, unsigned second call
    CHECK(jkind(&d, "contents.3.parts.0.thought") == JSON_TRUE);
    CHECK(!strcmp(jstr(&d, "contents.3.parts.1.functionCall.id"), "8fz1q2xw") && !strcmp(jstr(&d, "contents.3.parts.1.thoughtSignature"), "<Signature_A>+/="));
    CHECK(!strcmp(jstr(&d, "contents.3.parts.1.functionCall.args.units.system"), "metric"));
    CHECK(!strcmp(jstr(&d, "contents.3.parts.2.functionCall.id"), "k3m9p0vv") && llmt_path(&d, "contents.3.parts.2.thoughtSignature") == JSON_NONE);
    // results: both in one user content, names looked up by id
    CHECK(!strcmp(jstr(&d, "contents.4.parts.0.functionResponse.name"), "get_current_temperature"));
    CHECK(!strcmp(jstr(&d, "contents.4.parts.0.functionResponse.id"), "8fz1q2xw"));
    CHECK(!strcmp(jstr(&d, "contents.4.parts.1.functionResponse.response.error"), "timeout"));
    CHECK(llmt_path(&d, "contents.5") == JSON_NONE);
    json_free(&d);
    tr_free(&t);
}

TEST(test_gemini_stream_noid, "gemini: call without id gets a synthesized one, never sent back") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        if (seed) accum_free(a);
        CHECK(llmt_replay(gem(), "gemini/function_call_noid.sse", seed, a, ALL));
        CHECK(a->count == 2 && a->blocks[0].kind == PART_THINKING && !strcmp(bopaque(a, 0), "CiQB25FirstPartSig"));
        CHECK(a->blocks[1].kind == PART_TOOL_CALL && !strcmp(a->blocks[1].id, "gemini_call_0") && !strcmp(btext(a, 1), "{\"flight\":\"AA100\"}"));
        CHECK(a->stop == STOP_TOOL_USE);
    }
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "Check AA100");
    accum_commit(a, &t, PROV_GOOGLE, 0);
    accum_free(a);
    free(a);
    tr_add_tool_result(&t, tr_add_msg(&t, ROLE_USER), "gemini_call_0", "{\"status\":\"delayed\"}", 20, false);
    RequestOpts o = {};
    o.model = "gemini-2.5-flash-lite";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.0.thoughtSignature"), "CiQB25FirstPartSig"));
    CHECK(llmt_path(&d, "contents.1.parts.1.functionCall.id") == JSON_NONE);
    CHECK(!strcmp(jstr(&d, "contents.2.parts.0.functionResponse.name"), "check_flight"));
    CHECK(llmt_path(&d, "contents.2.parts.0.functionResponse.id") == JSON_NONE);
    json_free(&d);
    tr_free(&t);
}

TEST(test_gemini_stream_server_tools, "gemini: toolCall / toolResponse parts kept and replayed verbatim") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        if (seed) accum_free(a);
        CHECK(llmt_replay(gem(), "gemini/search_tools.sse", seed, a, ALL));
        CHECKF(a->count == 3, "seed %u: %u blocks", seed, a->count);
        CHECK(a->blocks[0].kind == PART_TOOL_CALL && (a->blocks[0].flags & PF_SERVER_TOOL) && !strcmp(a->blocks[0].name, "GOOGLE_SEARCH_WEB"));
        CHECK(!strcmp(a->blocks[0].id, "a7b3k9p2") && strstr(btext(a, 0), "northernmost city"));
        CHECK(strstr(bopaque(a, 0), "\"thoughtSignature\":\"SIG_toolcall\"") && strstr(bopaque(a, 0), "\"toolCall\":{"));
        CHECK(a->blocks[1].kind == PART_TOOL_RESULT && (a->blocks[1].flags & PF_SERVER_TOOL) && strstr(btext(a, 1), "search_suggestions"));
        CHECK(a->blocks[2].kind == PART_TOOL_CALL && !(a->blocks[2].flags & PF_SERVER_TOOL) && !strcmp(bopaque(a, 2), "SIG_fc"));
        CHECK(a->stop == STOP_TOOL_USE && a->usage.input == 250);
    }
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "Northernmost US city and its weather?");
    accum_commit(a, &t, PROV_GOOGLE, 0);
    accum_free(a);
    free(a);
    tr_add_tool_result(&t, tr_add_msg(&t, ROLE_USER), "m4q8z1v6", "Very cold", 9, false);
    RequestOpts o = {};
    o.model = "gemini-4-hydrogen";
    JsonDoc d = {};
    CHECK(build(&t, &o, &d));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.0.toolCall.toolType"), "GOOGLE_SEARCH_WEB") && !strcmp(jstr(&d, "contents.1.parts.0.toolCall.id"), "a7b3k9p2"));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.0.thoughtSignature"), "SIG_toolcall"));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.1.toolResponse.response.search_suggestions"), "<div>...</div>"));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.1.thoughtSignature"), "SIG_toolresp"));
    CHECK(!strcmp(jstr(&d, "contents.1.parts.2.functionCall.name"), "getWeather") && !strcmp(jstr(&d, "contents.1.parts.2.thoughtSignature"), "SIG_fc"));
    CHECK(!strcmp(jstr(&d, "contents.2.parts.0.functionResponse.name"), "getWeather"));
    json_free(&d);
    tr_free(&t);
}

TEST(test_gemini_stream_endings, "gemini: safety, max tokens, error chunk, blocked prompt, cut stream") {
    StreamAccum* a = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed : SEEDS) {
        CHECK(llmt_replay(gem(), "gemini/safety.sse", seed, a, ALL));
        CHECK(a->stop == STOP_REFUSAL && !a->error && a->count == 1 && !strcmp(btext(a, 0), "Here is how") && !a->blocks[0].open);
        accum_free(a);

        CHECK(llmt_replay(gem(), "gemini/max_tokens.sse", seed, a, ALL));
        CHECK(a->stop == STOP_MAX_TOKENS && a->count == 1 && a->usage.reasoning == 128);
        accum_free(a);

        CHECK(llmt_replay(gem(), "gemini/error.sse", seed, a, ALL));
        CHECK(a->error && a->retryable && a->status == 503 && strstr(a->error_msg, "overloaded"));
        CHECK(a->count == 1 && a->blocks[0].open && !strcmp(btext(a, 0), "Start"));
        accum_free(a);

        CHECK(llmt_replay(gem(), "gemini/text_thoughts.sse", seed, a, 700));     // cut inside the 3rd chunk
        CHECK(a->error && a->retryable && a->count >= 1 && a->blocks[a->count - 1].open);
        accum_free(a);
    }
    free(a);

    const ProviderAdapter* p = gem();
    void* st = calloc(1, p->stream_state_size);
    p->stream_init(st);
    StreamAccum* b = (StreamAccum*)malloc(sizeof(StreamAccum));
    accum_init(b);
    StreamSink sink = accum_sink(b);
    const char* datas[] = {
        "garbage", "[]", "{\"candidates\":\"x\"}", "{\"candidates\":[{\"content\":{\"parts\":[7,{\"text\":5},{\"functionCall\":\"no\"}]}}]}",
        "{\"promptFeedback\":{\"blockReason\":\"PROHIBITED_CONTENT\"},\"usageMetadata\":{\"promptTokenCount\":9}}",
        "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"after stop\"}]},\"finishReason\":\"STOP\"}]}",
    };
    for (const char* s : datas) {
        SseEvent ev = { "", s, (u32)strlen(s), "" };
        p->stream_sse(st, &ev, &sink);
    }
    p->stream_end(st, &sink);
    CHECK(b->stop == STOP_REFUSAL && !b->error && b->count == 0 && b->usage.input == 9);
    p->stream_free(st);
    free(st);
    accum_free(b);
    free(b);
}
