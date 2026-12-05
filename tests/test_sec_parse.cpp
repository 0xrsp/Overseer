// Security review: parsers of untrusted bytes (JSON, JSON-RPC, SSE, provider streams) on hostile and random input.
#include "core/json.h"
#include "llm/provider.h"
#include "llm/transcript.h"
#include "mcp/jsonrpc.h"
#include "net/sse.h"
#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
u32 sec_rnd(u32* s) {
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}
}  // namespace

// ---- JSON ----------------------------------------------------------------------------------------------------

static bool sec_u64_of(const char* json, u64* v) {
    JsonDoc d = {};
    const bool ok = json_parse(&d, json, (u32)strlen(json)) && json_u64(&d, 0, v);
    json_free(&d);
    return ok;
}

TEST(test_sec_json_u64, "sec: json_u64 takes digits only and never wraps") {
    u64 v = 0;
    CHECK(sec_u64_of("12", &v) && v == 12);
    CHECK(sec_u64_of("\"0xFF\"", &v) && v == 255);
    CHECK(sec_u64_of("18446744073709551615", &v) && v == ~0ull);
    CHECK(!sec_u64_of("18446744073709551616", &v));        // was clamped to the maximum
    CHECK(!sec_u64_of("\" -1\"", &v));                      // was 2^64 - 1
    CHECK(!sec_u64_of("\"+5\"", &v));
    CHECK(!sec_u64_of("\" 5\"", &v));
    CHECK(!sec_u64_of("\"0x\"", &v));
    CHECK(!sec_u64_of("\"0x1G\"", &v));
    CHECK(!sec_u64_of("\"0x10000000000000000\"", &v));
    CHECK(!sec_u64_of("-1", &v));
    CHECK(!sec_u64_of("1.5", &v));
    CHECK(!sec_u64_of("1e3", &v));
    CHECK(!sec_u64_of("\"\"", &v));
}

TEST(test_sec_json_escapes, "sec: JSON escapes: NUL, lone and paired surrogates") {
    JsonDoc d = {};
    const char* s = "\"a\\u0000b\"";
    CHECK(json_parse(&d, s, (u32)strlen(s)));
    const JsonNode* n = json_node(&d, 0);
    CHECK(n && n->len == 3 && !memcmp(json_str(&d, 0), "a\0b", 3));
    s = "\"\\ud800\\u0041\"";       // lone high half: U+FFFD, and the next escape is still a character
    CHECK(json_parse(&d, s, (u32)strlen(s)) && !strcmp(json_str(&d, 0), "\xEF\xBF\xBD" "A"));
    s = "\"\\udc00x\"";
    CHECK(json_parse(&d, s, (u32)strlen(s)) && !strcmp(json_str(&d, 0), "\xEF\xBF\xBDx"));
    s = "\"\\ud800\"";
    CHECK(json_parse(&d, s, (u32)strlen(s)) && !strcmp(json_str(&d, 0), "\xEF\xBF\xBD"));
    s = "\"\\ud83d\\ude00\"";
    CHECK(json_parse(&d, s, (u32)strlen(s)) && !strcmp(json_str(&d, 0), "\xF0\x9F\x98\x80"));
    s = "\"\\ud800\\u00";
    CHECK(!json_parse(&d, s, (u32)strlen(s)));
    s = "\"\\u12\"";
    CHECK(!json_parse(&d, s, (u32)strlen(s)));
    s = "\"tab\there\"";
    CHECK(!json_parse(&d, s, (u32)strlen(s)));               // raw control character
    s = "1e999";
    CHECK(json_parse(&d, s, (u32)strlen(s)) && json_kind(&d, 0) == JSON_NUMBER);
    json_free(&d);
}

TEST(test_sec_json_depth, "sec: JSON nesting limit; the deepest accepted document writes back valid") {
    Vec<char> s = {};
    for (u32 i = 0; i + 1 < JSON_MAX_DEPTH; ++i) buf_append(&s, "[", 1);
    buf_append(&s, "[1,2]", 5);
    for (u32 i = 0; i + 1 < JSON_MAX_DEPTH; ++i) buf_append(&s, "]", 1);
    JsonDoc d = {};
    CHECK(json_parse(&d, s.data, s.count));
    Vec<char> out = {};
    JsonWriter w;
    jw_init(&w, &out);
    jrpc_write_value(&w, &d, 0);
    CHECKF(out.count == s.count && !memcmp(out.data, s.data, s.count), "rewritten: %.*s", (int)out.count, out.data);
    // One level more fails cleanly; so does a megabyte of '[' (no recursion past the limit).
    Vec<char> deeper = {};
    buf_append(&deeper, "[", 1);
    buf_append(&deeper, s.data, s.count);
    buf_append(&deeper, "]", 1);
    CHECK(!json_parse(&d, deeper.data, deeper.count));
    deeper.count = 0;
    for (u32 i = 0; i < 1000000; ++i) buf_append(&deeper, "[", 1);
    CHECK(!json_parse(&d, deeper.data, deeper.count));
    json_free(&d);
    vec_free(&s);
    vec_free(&out);
    vec_free(&deeper);
}

TEST(test_sec_json_fuzz, "sec: JSON parser on mutated / truncated input; accepted documents re-serialize") {
    const char* base = "{\"a\":[1,-2.5e3,true,false,null,\"x\\n\\u00e9\\ud83d\\ude00\"],\"b\":{\"c\":{}},\"d\":\"\"}";
    static const char ALPHA[] = "{}[]\",:\\u0123456789abcdefE+-.tnrlsx \x01\x80\xff";
    const u32 base_len = (u32)strlen(base);
    char buf[256];
    u32 seed = 1, accepted = 0, bad = 0;
    JsonDoc d = {}, e = {};
    Vec<char> out = {};
    for (u32 it = 0; it < 20000; ++it) {
        u32 n = base_len;
        memcpy(buf, base, n);
        const u32 muts = 1 + sec_rnd(&seed) % 4;
        for (u32 m = 0; m < muts; ++m) {
            const u32 at = sec_rnd(&seed) % (n + 1);
            const char c = ALPHA[sec_rnd(&seed) % (sizeof(ALPHA) - 1)];
            switch (sec_rnd(&seed) % 3) {
                case 0: if (at < n) buf[at] = c; break;
                case 1: if (at < n) { memmove(buf + at, buf + at + 1, n - at - 1); --n; } break;
                default:
                    if (n + 1 < sizeof(buf)) { memmove(buf + at + 1, buf + at, n - at); buf[at] = c; ++n; }
                    break;
            }
        }
        if (sec_rnd(&seed) % 4 == 0) n = sec_rnd(&seed) % (n + 1);
        if (!json_parse(&d, buf, n)) continue;
        ++accepted;
        out.count = 0;
        JsonWriter w;
        jw_init(&w, &out);
        jrpc_write_value(&w, &d, 0);
        if (!out.count || !json_parse(&e, out.data, out.count)) ++bad;
    }
    CHECKF(accepted > 100 && !bad, "accepted %u, rewritten invalid %u", accepted, bad);
    json_free(&d);
    json_free(&e);
    vec_free(&out);
}

// ---- JSON-RPC ------------------------------------------------------------------------------------------------

namespace {
struct SecRpcGot {
    u32 calls;
    u8 status;
    i64 code;
};
}  // namespace

static void sec_rpc_got(void* user, JrpcReply* r) {
    SecRpcGot* g = (SecRpcGot*)user;
    ++g->calls;
    g->status = r->status;
    g->code = r->code;
}

static bool sec_rpc_send(void*, const JrpcOutMsg*) { return true; }

static void sec_rpc_reply(JrpcConn* c, u64 id, const char* code) {
    char msg[200];
    snprintf(msg, sizeof(msg), "{\"jsonrpc\":\"2.0\",\"id\":%llu,\"error\":{\"code\":%s,\"message\":\"x\"}}",
             (unsigned long long)id, code);
    jrpc_receive(c, msg, (u32)strlen(msg));
}

TEST(test_sec_jrpc_hostile_ids_codes, "sec: JSON-RPC: out-of-range error codes, ids that would wrap") {
    JrpcHandlers h = {};
    h.send = sec_rpc_send;
    JrpcConn* c = jrpc_open(&h);
    CHECK(c != nullptr);
    if (!c) return;
    SecRpcGot g = {};
    static const char* const CODES[] = { "1e999", "-1e999", "-1e300", "9.3e18" };
    for (const char* code : CODES) {
        const u64 id = jrpc_request(c, "m", nullptr, 0, 0, sec_rpc_got, &g);
        const u32 before = g.calls;
        sec_rpc_reply(c, id, code);
        CHECKF(g.calls == before + 1 && g.status == JRPC_ERROR && g.code == 0, "code %s -> %lld", code, (long long)g.code);
    }
    const u64 id = jrpc_request(c, "m", nullptr, 0, 0, sec_rpc_got, &g);
    sec_rpc_reply(c, id, "-32000.5");
    CHECK(g.status == JRPC_ERROR && g.code == -32000);
    // 2^64 + id: 20 digits that wrap to a pending id must not answer it.
    const u64 id2 = jrpc_request(c, "m", nullptr, 0, 0, sec_rpc_got, &g);
    const u32 calls = g.calls;
    char msg[200];
    snprintf(msg, sizeof(msg), "{\"jsonrpc\":\"2.0\",\"id\":18446744073709551%03llu,\"result\":{}}", 616ull + id2);
    jrpc_receive(c, msg, (u32)strlen(msg));
    CHECK(g.calls == calls && jrpc_pending(c, id2));
    jrpc_free(c);       // completes id2 with JRPC_CLOSED
    CHECK(g.calls == calls + 1 && g.status == JRPC_CLOSED);
}

// ---- SSE -----------------------------------------------------------------------------------------------------

namespace {
struct SecSseGot {
    u32 n;
    char data[64];
    char id[128];
};
}  // namespace

static void sec_sse_got(void* user, const SseEvent* ev) {
    SecSseGot* g = (SecSseGot*)user;
    ++g->n;
    strncpy_s(g->data, ev->data, _TRUNCATE);
    strncpy_s(g->id, ev->id, _TRUNCATE);
}

TEST(test_sec_sse_cut_line, "sec: SSE: the rest of an oversized line is not parsed as a field") {
    SseParser p;
    sse_init(&p);
    SecSseGot g = {};
    const u32 CHUNK = 1u << 20;
    char* x = (char*)malloc(CHUNK);
    CHECK(x != nullptr);
    if (!x) return;
    memset(x, 'x', CHUNK);
    sse_feed(&p, "data: ", 6, sec_sse_got, &g);
    for (u32 sent = 0; sent <= SSE_MAX_EVENT; sent += CHUNK) sse_feed(&p, x, CHUNK, sec_sse_got, &g);
    // The line is cut at a chunk boundary: what follows up to its newline belongs to it, not to a new "id:" line.
    const char* tail = "id: injected\n\ndata: ok\n\n";
    sse_feed(&p, tail, (u32)strlen(tail), sec_sse_got, &g);
    CHECKF(g.n == 1 && !strcmp(g.data, "ok") && !g.id[0], "events %u, data '%s', id '%s'", g.n, g.data, g.id);
    CHECK(p.dropped == 1);
    // The parser goes on normally afterwards (here with a CR LF split across chunks).
    sse_feed(&p, "data: y\r", 8, sec_sse_got, &g);
    sse_feed(&p, "\n\n", 2, sec_sse_got, &g);
    CHECK(g.n == 2 && !strcmp(g.data, "y"));
    sse_free(&p);
    free(x);
}

// ---- provider stream parsers -----------------------------------------------------------------------------------

namespace {
const char* const SEC_KEYS[] = {
    "type", "index", "content_block", "delta", "text", "thinking", "signature", "partial_json", "id", "name", "input",
    "message", "model", "usage", "input_tokens", "output_tokens", "stop_reason", "error", "content", "url", "title",
    "tool_use_id", "error_code", "output_index", "content_index", "item", "call_id", "arguments", "summary",
    "encrypted_content", "action", "response", "incomplete_details", "reason", "code", "part", "item_id", "phase",
    "refusal", "candidates", "parts", "functionCall", "toolCall", "toolResponse", "args", "thoughtSignature", "thought",
    "finishReason", "finishMessage", "usageMetadata", "promptFeedback", "blockReason", "choices", "tool_calls",
    "function", "reasoning_content", "reasoning", "finish_reason", "data", "summary_index", "status", "modelVersion",
    "responseId", "promptTokenCount", "cachedContentTokenCount", "input_tokens_details", "cached_tokens",
};
const char* const SEC_STRS[] = {
    "message_start", "content_block_start", "content_block_delta", "content_block_stop", "message_delta",
    "message_stop", "error", "ping", "text", "thinking", "redacted_thinking", "tool_use", "server_tool_use",
    "web_search_tool_result", "mcp_tool_use", "text_delta", "thinking_delta", "signature_delta", "input_json_delta",
    "response.created", "response.output_item.added", "response.content_part.added", "response.output_text.delta",
    "response.refusal.delta", "response.reasoning_summary_text.delta", "response.function_call_arguments.delta",
    "response.reasoning_summary_part.added", "response.output_item.done", "response.completed", "response.incomplete",
    "response.failed", "reasoning", "function_call", "web_search_call", "output_text", "refusal", "STOP",
    "MAX_TOKENS", "SAFETY", "MALFORMED_FUNCTION_CALL", "tool_calls", "length", "end_turn", "{\"a\":[1,2]}", "{", "",
    "\xFF\xFE", "a\\u0000b", "x_error", "content_filter",
};
const char* const SEC_NUMS[] = { "0", "1", "2", "7", "63", "64", "127", "128", "-1", "1e999", "4294967296",
                                 "18446744073709551615", "0.5", "1048576" };

void sec_gen(Vec<char>* o, u32* seed, u32 depth) {
    const u32 k = sec_rnd(seed) % 10;
    if (depth < 4 && k < 4) {
        buf_append(o, "{", 1);
        const u32 n = 1 + sec_rnd(seed) % 5;
        for (u32 i = 0; i < n; ++i) {
            if (i) buf_append(o, ",", 1);
            buf_printf(o, "\"%s\":", SEC_KEYS[sec_rnd(seed) % ARRAY_COUNT(SEC_KEYS)]);
            sec_gen(o, seed, depth + 1);
        }
        buf_append(o, "}", 1);
    } else if (depth < 4 && k < 6) {
        buf_append(o, "[", 1);
        const u32 n = sec_rnd(seed) % 4;
        for (u32 i = 0; i < n; ++i) {
            if (i) buf_append(o, ",", 1);
            sec_gen(o, seed, depth + 1);
        }
        buf_append(o, "]", 1);
    } else if (k < 8) {
        buf_append(o, "\"", 1);
        const char* s = SEC_STRS[sec_rnd(seed) % ARRAY_COUNT(SEC_STRS)];
        json_escape(o, s, (u32)strlen(s));
        buf_append(o, "\"", 1);
    } else if (k < 9) {
        const char* s = SEC_NUMS[sec_rnd(seed) % ARRAY_COUNT(SEC_NUMS)];
        buf_append(o, s, (u32)strlen(s));
    } else {
        static const char* const LIT[] = { "true", "false", "null" };
        const char* s = LIT[sec_rnd(seed) % 3];
        buf_append(o, s, (u32)strlen(s));
    }
}

// An event: mostly an object with a "type" from the vocabulary; sometimes junk or "[DONE]".
void sec_event(Vec<char>* o, u32* seed) {
    o->count = 0;
    const u32 k = sec_rnd(seed) % 20;
    if (k == 0) {
        buf_append(o, "[DONE]", 6);
    } else if (k == 1) {
        sec_gen(o, seed, 0);
    } else {
        buf_append(o, "{\"type\":\"", 9);
        const char* type = SEC_STRS[sec_rnd(seed) % ARRAY_COUNT(SEC_STRS)];
        json_escape(o, type, (u32)strlen(type));
        buf_append(o, "\"", 1);
        const u32 n = sec_rnd(seed) % 5;
        for (u32 i = 0; i < n; ++i) {
            buf_printf(o, ",\"%s\":", SEC_KEYS[sec_rnd(seed) % ARRAY_COUNT(SEC_KEYS)]);
            sec_gen(o, seed, 1);
        }
        buf_append(o, "}", 1);
    }
    if (sec_rnd(seed) % 16 == 0 && o->count) o->count = sec_rnd(seed) % o->count;    // truncated
    buf_append(o, "", 0);
}
}  // namespace

TEST(test_sec_stream_fuzz, "sec: provider stream parsers on random / wrong-typed events") {
    StreamAccum* acc = (StreamAccum*)malloc(sizeof(StreamAccum));
    CHECK(acc != nullptr);
    if (!acc) return;
    Vec<char> ev = {};
    u32 seed = 42, streams = 0, bad = 0;
    for (u8 prov = PROV_ANTHROPIC; prov < PROV_COUNT; ++prov) {
        const ProviderAdapter* a = provider_adapter(prov);
        if (!a || !a->stream_sse || !a->stream_state_size) continue;
        void* state = malloc(a->stream_state_size);
        if (!state) continue;
        for (u32 s = 0; s < 300; ++s) {
            memset(state, 0, a->stream_state_size);
            a->stream_init(state);
            accum_init(acc);
            const StreamSink sink = accum_sink(acc);
            const u32 events = 1 + sec_rnd(&seed) % 40;
            for (u32 i = 0; i < events; ++i) {
                sec_event(&ev, &seed);
                static const char* const NAMES[] = { "", "message_start", "content_block_delta", "error", "ping" };
                SseEvent e = { NAMES[sec_rnd(&seed) % ARRAY_COUNT(NAMES)], ev.data, ev.count, "" };
                a->stream_sse(state, &e, &sink);
            }
            a->stream_end(state, &sink);
            a->stream_free(state);
            if (acc->count > STREAM_MAX_BLOCKS) ++bad;
            Transcript t = {};
            if (accum_commit(acc, &t, prov, 0) == ~0u) ++bad;
            tr_free(&t);
            accum_free(acc);
            ++streams;
        }
        free(state);
    }
    CHECKF(streams >= 900 && !bad, "streams %u, bad %u", streams, bad);
    vec_free(&ev);
    free(acc);
}
