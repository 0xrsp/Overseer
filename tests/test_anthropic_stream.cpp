// Anthropic adapter: recorded streams (tests/data/anthropic/*.sse, written from the docs' streaming examples) fed in
// random chunk sizes through the SSE parser into a StreamAccum, committed, then replayed into a new request.
#include "core/json.h"
#include "llm/provider.h"
#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

struct Feed {
    const ProviderAdapter* a;
    void* state;
    StreamSink sink;
};

void on_sse(void* user, const SseEvent* ev) {
    Feed* f = (Feed*)user;
    f->a->stream_sse(f->state, ev, &f->sink);
}

// Streams a fixture into `acc` with chunk sizes from a small LCG (1..61 bytes). False when the file is missing.
bool run_fixture(const char* name, u32 seed, StreamAccum* acc) {
    char path[512];
    u32 len = 0;
    char* bytes = test_read_file(test_data_path(name, path, sizeof(path)), &len);
    CHECKF(bytes, "missing fixture %s", path);
    if (!bytes) return false;
    accum_init(acc);
    Feed f = { provider_adapter(PROV_ANTHROPIC), nullptr, accum_sink(acc) };
    f.state = calloc(1, f.a->stream_state_size);
    f.a->stream_init(f.state);
    SseParser p;
    sse_init(&p);
    u32 x = seed * 2654435761u + 1;
    for (u32 i = 0; i < len;) {
        x = x * 1664525u + 1013904223u;
        u32 n = 1 + (x >> 24) % 61;
        if (n > len - i) n = len - i;
        sse_feed(&p, bytes + i, n, on_sse, &f);
        i += n;
    }
    sse_finish(&p, on_sse, &f);
    f.a->stream_end(f.state, &f.sink);
    f.a->stream_free(f.state);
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

// User question, the committed reply (tagged `provider`), a follow-up; then the request for the next turn.
bool replay(const StreamAccum* acc, u8 provider, JsonDoc* d, Vec<char>* body) {
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "question");
    const u32 m = accum_commit(acc, &t, provider, 1);
    if (t.msgs.data[m].stop == STOP_TOOL_USE)
        for (u32 i = 0; i < t.msgs.data[m].part_count; ++i) {
            const Part* p = tr_part(&t, m, i);
            if (p->kind != PART_TOOL_CALL || (p->flags & PF_SERVER_TOOL)) continue;
            char id[128];
            strncpy_s(id, tr_s(&t, p->id), _TRUNCATE);
            if (t.msgs.data[t.msgs.count - 1].role != ROLE_USER) tr_add_msg(&t, ROLE_USER);
            tr_add_tool_result(&t, t.msgs.count - 1, id, "ok", 2, false);
        }
    else
        tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "thanks");
    RequestOpts o = {};
    o.model = "claude-opus-5-5";
    o.effort = EFF_DEFAULT;
    char path[64];
    body->count = 0;
    const bool ok = provider_adapter(PROV_ANTHROPIC)->build_request(&t, &o, path, sizeof(path), body) &&
                    json_parse(d, body->data, body->count);
    CHECKF(ok, "replay request: %s", d->err);
    tr_free(&t);
    return ok;
}

}  // namespace

TEST(test_anthropic_stream_text, "anthropic: text stream, usage, any chunking") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    for (u32 seed = 0; seed < 8; ++seed) {
        if (!run_fixture("anthropic/text.sse", seed, acc)) break;
        CHECK(acc->started && !acc->error && acc->stop == STOP_END);
        CHECK(!strcmp(acc->model, "claude-opus-5-5") && !strcmp(acc->response_id, "msg_1nZdL29xx5MUA1yADyHTEsnR8uuvGzszyY"));
        CHECK(acc->count == 1 && acc->blocks[0].kind == PART_TEXT && !acc->blocks[0].open);
        CHECK(acc->blocks[0].text.count && !strcmp(acc->blocks[0].text.data, "Hello!"));
        CHECK(acc->usage.input == 25 && acc->usage.output == 15);
        accum_free(acc);
    }
    free(acc);
}

TEST(test_anthropic_stream_thinking, "anthropic: thinking + signature stream and replay") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    JsonDoc d = {};
    Vec<char> body = {};
    for (u32 seed = 0; seed < 6; ++seed) {
        if (!run_fixture("anthropic/thinking.sse", seed, acc)) break;
        CHECK(acc->count == 2 && acc->blocks[0].kind == PART_THINKING && acc->blocks[1].kind == PART_TEXT);
        CHECK(strstr(acc->blocks[0].text.data, "1071 = 2 × 462 + 147\n462 = 3 × 147 + 21") != nullptr);
        CHECK(acc->blocks[0].opaque.count && !strcmp(acc->blocks[0].opaque.data, "EqQBCgIYAhIM1gbcDa9GJwZA2b3hGgxBdjrkzLoky3dl1pkiMOYds"));
        CHECK(acc->usage.cache_write == 2048 && acc->usage.cache_read == 4096 && acc->usage.input == 12 && acc->usage.output == 210);
        if (seed == 0) {
            if (replay(acc, PROV_ANTHROPIC, &d, &body)) {       // signature round-trips unchanged
                CHECK(!strcmp(jstr(&d, "messages.1.role"), "assistant") && jcount(&d, "messages.1.content") == 2);
                CHECK(!strcmp(jstr(&d, "messages.1.content.0.type"), "thinking"));
                CHECK(!strcmp(jstr(&d, "messages.1.content.0.signature"), "EqQBCgIYAhIM1gbcDa9GJwZA2b3hGgxBdjrkzLoky3dl1pkiMOYds"));
                CHECK(!strncmp(jstr(&d, "messages.1.content.0.thinking"), "I need to find the GCD", 22));
                CHECK(!strcmp(jstr(&d, "messages.1.content.1.text"), "The greatest common divisor of 1071 and 462 is **21**."));
            }
            if (replay(acc, PROV_GOOGLE, &d, &body)) {          // foreign thinking dropped, its text kept
                CHECK(jcount(&d, "messages.1.content") == 1 && !strcmp(jstr(&d, "messages.1.content.0.type"), "text"));
                CHECK(!strstr(body.data, "EqQBCgIYAhIM"));
            }
        }
        accum_free(acc);
    }
    vec_free(&body);
    json_free(&d);
    free(acc);
}

TEST(test_anthropic_stream_tool_use, "anthropic: tool use with input_json_delta split mid-token") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    JsonDoc d = {};
    Vec<char> body = {};
    for (u32 seed = 0; seed < 6; ++seed) {
        if (!run_fixture("anthropic/tool_use.sse", seed, acc)) break;
        CHECK(acc->stop == STOP_TOOL_USE && acc->count == 2);
        CHECK(!strcmp(acc->blocks[0].text.data, "Okay, let's check the weather for San Francisco, CA:"));
        const StreamBlock* b = &acc->blocks[1];
        CHECK(b->kind == PART_TOOL_CALL && !strcmp(b->id, "toolu_01T1x1fJ34qAmk2tNTrN7Up6") && !strcmp(b->name, "get_weather"));
        CHECK(b->text.count && !strcmp(b->text.data, "{\"location\": \"San Francisco, CA\"}"));
        if (seed == 0 && replay(acc, PROV_ANTHROPIC, &d, &body)) {
            CHECK(!strcmp(jstr(&d, "messages.1.content.1.input.location"), "San Francisco, CA"));
            CHECK(!strcmp(jstr(&d, "messages.2.content.0.tool_use_id"), "toolu_01T1x1fJ34qAmk2tNTrN7Up6"));
        }
        accum_free(acc);
    }
    vec_free(&body);
    json_free(&d);
    free(acc);
}

TEST(test_anthropic_stream_redacted, "anthropic: redacted thinking kept opaque and replayed") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    JsonDoc d = {};
    Vec<char> body = {};
    if (run_fixture("anthropic/redacted.sse", 3, acc)) {
        CHECK(acc->count == 3 && acc->stop == STOP_TOOL_USE);
        CHECK(acc->blocks[0].kind == PART_THINKING && (acc->blocks[0].flags & PF_REDACTED) && !acc->blocks[0].text.count);
        CHECK(acc->blocks[0].opaque.count && !strncmp(acc->blocks[0].opaque.data, "EmwKAhgBEgy3va3pzix", 19));
        CHECK(!strcmp(acc->blocks[1].opaque.data, "Es8CCkYICxIM"));
        CHECK(!strcmp(acc->blocks[2].text.data, "{\"path\": \"auth.py\", \"content\": \"...\"}"));
        if (replay(acc, PROV_ANTHROPIC, &d, &body)) {
            CHECK(jcount(&d, "messages.1.content") == 3);
            CHECK(!strcmp(jstr(&d, "messages.1.content.0.type"), "redacted_thinking"));
            CHECK(!strncmp(jstr(&d, "messages.1.content.0.data"), "EmwKAhgBEgy3va3pzix", 19));
            CHECK(!strcmp(jstr(&d, "messages.1.content.1.signature"), "Es8CCkYICxIM"));
            CHECK(!strcmp(jstr(&d, "messages.1.content.2.input.path"), "auth.py"));
        }
        accum_free(acc);
    }
    vec_free(&body);
    json_free(&d);
    free(acc);
}

TEST(test_anthropic_stream_web_search, "anthropic: web search server tool blocks stored raw and replayed") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    JsonDoc d = {};
    Vec<char> body = {};
    for (u32 seed = 0; seed < 4; ++seed) {
        if (!run_fixture("anthropic/web_search.sse", seed, acc)) break;
        CHECK(acc->count == 4 && acc->stop == STOP_END);
        const StreamBlock* use = &acc->blocks[1];
        const StreamBlock* res = &acc->blocks[2];
        CHECK(use->kind == PART_TOOL_CALL && (use->flags & PF_SERVER_TOOL) && !strcmp(use->name, "web_search"));
        CHECK(!strcmp(use->text.data, "{\"query\": \"weather NYC today\"}"));
        CHECK(use->opaque.count && strstr(use->opaque.data, "\"type\":\"server_tool_use\"") && strstr(use->opaque.data, "\"input\":{\"query\":\"weather NYC today\"}"));
        CHECK(res->kind == PART_TOOL_RESULT && (res->flags & PF_SERVER_TOOL) && !(res->flags & PF_ERROR));
        CHECK(!strcmp(res->id, "srvtoolu_014hJH82Qum7Td6UV8gDXThB") && !strcmp(res->name, "web_search_tool_result"));
        CHECK(strstr(res->text.data, "New York, NY Weather Forecast — https://www.accuweather.com/") != nullptr);
        CHECK(res->opaque.count && strstr(res->opaque.data, "\"encrypted_content\":\"EqgfCioIARgBIiQ3YTAwMjY1Mi1m\""));
        CHECK(!strcmp(acc->blocks[3].text.data, "Here's the current weather information for New York City: partly cloudy."));
        CHECK(acc->usage.input == 10682 && acc->usage.output == 510);
        if (seed == 0 && replay(acc, PROV_ANTHROPIC, &d, &body)) {
            CHECK(jcount(&d, "messages.1.content") == 4);
            CHECK(!strcmp(jstr(&d, "messages.1.content.1.type"), "server_tool_use"));
            CHECK(!strcmp(jstr(&d, "messages.1.content.1.id"), "srvtoolu_014hJH82Qum7Td6UV8gDXThB"));
            CHECK(!strcmp(jstr(&d, "messages.1.content.1.input.query"), "weather NYC today"));
            CHECK(!strcmp(jstr(&d, "messages.1.content.2.type"), "web_search_tool_result"));
            CHECK(!strcmp(jstr(&d, "messages.1.content.2.content.0.encrypted_content"), "Ev0DCioIAxgCIiQ3NmU4ZmI4OC1k"));
            CHECK(json_kind(&d, jpath(&d, "messages.1.content.2.content.0.page_age")) == JSON_NULL);
        }
        if (seed == 0 && replay(acc, PROV_OPENAI, &d, &body)) {     // another provider's server blocks: dropped
            CHECK(jcount(&d, "messages.1.content") == 2 && !strstr(body.data, "srvtoolu_"));
        }
        accum_free(acc);
    }
    vec_free(&body);
    json_free(&d);
    free(acc);
}

TEST(test_anthropic_stream_errors, "anthropic: error event and truncated stream") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    if (run_fixture("anthropic/error.sse", 1, acc)) {
        CHECK(acc->error && acc->retryable && acc->status == 529 && acc->stop == STOP_ERROR);
        CHECK(!strcmp(acc->error_msg, "Overloaded") && !strcmp(acc->blocks[0].text.data, "Partial ans"));
        accum_free(acc);
    }
    JsonDoc d = {};
    Vec<char> body = {};
    if (run_fixture("anthropic/truncated.sse", 2, acc)) {
        CHECK(acc->error && acc->retryable && acc->status == 0 && !strcmp(acc->error_msg, "stream ended early"));
        CHECK(acc->count == 2 && !acc->blocks[0].open && acc->blocks[1].open);
        CHECK(!strcmp(acc->blocks[1].text.data, "{\"path\": \"src/ma"));
        Transcript t = {};
        tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "fix the build");
        const u32 m = accum_commit(acc, &t, PROV_ANTHROPIC, 1);
        CHECK(m == 1 && (tr_part(&t, m, 1)->flags & PF_PARTIAL) && !(tr_part(&t, m, 0)->flags & PF_PARTIAL));
        tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "continue");
        RequestOpts o = {};
        o.model = "claude-opus-5-5";
        o.effort = EFF_DEFAULT;
        char path[64];
        if (provider_adapter(PROV_ANTHROPIC)->build_request(&t, &o, path, sizeof(path), &body) && json_parse(&d, body.data, body.count)) {
            CHECK(!strcmp(jstr(&d, "messages.1.content.0.signature"), "EuYBCkQYAiJA"));     // closed thinking kept
            CHECK(jcount(&d, "messages.1.content.1.input") == 0);                           // cut-off args → {}
        }
        tr_free(&t);
        accum_free(acc);
    }
    vec_free(&body);
    json_free(&d);
    free(acc);
}

TEST(test_anthropic_stream_garbage, "anthropic: malformed events degrade") {
    const ProviderAdapter* a = provider_adapter(PROV_ANTHROPIC);
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    accum_init(acc);
    StreamSink sink = accum_sink(acc);
    void* st = calloc(1, a->stream_state_size);
    a->stream_init(st);
    const char* events[] = {
        "not json", "[1,2]", "{\"type\":\"content_block_delta\",\"index\":5,\"delta\":{\"type\":\"text_delta\",\"text\":\"x\"}}",
        "{\"type\":\"content_block_start\",\"index\":99999999999,\"content_block\":{\"type\":\"server_tool_use\"}}",
        "{\"type\":\"content_block_start\",\"index\":1,\"content_block\":{}}",
        "{\"type\":\"content_block_stop\",\"index\":7}", "{\"type\":\"message_delta\",\"usage\":\"x\"}", "{}",
    };
    for (const char* s : events) {
        SseEvent ev = { "", s, (u32)strlen(s), "" };
        a->stream_sse(st, &ev, &sink);
    }
    a->stream_end(st, &sink);
    CHECK(acc->error && !strcmp(acc->error_msg, "stream ended early"));
    a->stream_free(st);
    free(st);
    accum_free(acc);
    free(acc);
}
