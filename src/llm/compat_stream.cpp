// OpenAI-compatible chat completions stream parser: "data: {chunk}" lines without event names, ending with
// "data: [DONE]". choices[0].delta carries content (text), reasoning_content / reasoning (thinking) and tool_calls
// (keyed by index: id + name in the first chunk, arguments in pieces); a last chunk with empty choices carries usage.
// Block indices: one per text / thinking run (a switch opens a new block, so order is kept), one per tool call.
#include "core/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

void anthropic_json_copy(JsonWriter* w, const JsonDoc* d, u32 n);     // re-serializes a parsed node (anthropic_request.cpp)

namespace {

constexpr u32 TOOL_SLOTS = 64;
constexpr u32 NO_BLOCK = 0xFFFFFFFFu;

struct CompatState {
    JsonDoc doc;
    bool started, stopped, failed;
    u8 finish;                  // StopReason from finish_reason (STOP_NONE until seen)
    u8 run_kind;                // PART_TEXT / PART_THINKING of the open run block
    u32 run_block;              // NO_BLOCK when none is open
    u32 next_block;
    u32 tool_block[TOOL_SLOTS]; // tool_calls[].index → block index (NO_BLOCK = unseen or closed)
    u32 tool_count;             // calls seen (generated ids)
};

void emit(const StreamSink* sink, StreamEvent* e) { sink_emit(sink, e); }

void emit_simple(const StreamSink* sink, u8 kind, u32 index) {
    StreamEvent e = {};
    e.kind = kind;
    e.index = index;
    emit(sink, &e);
}

void emit_text(const StreamSink* sink, u8 kind, u32 index, const char* s, u32 len) {
    if (!len) return;
    StreamEvent e = {};
    e.kind = kind;
    e.index = index;
    e.text = s;
    e.len = len;
    emit(sink, &e);
}

const char* get_str(const JsonDoc* d, u32 obj, const char* key, u32* len) {
    const JsonNode* x = json_node(d, json_get(d, obj, key));
    if (!x || x->kind != JSON_STRING) { *len = 0; return ""; }
    *len = x->len;
    return d->strs.data + x->str;
}

u64 get_u64(const JsonDoc* d, u32 obj, const char* key) {
    u64 v = 0;
    return json_u64(d, json_get(d, obj, key), &v) ? v : 0;
}

// Appends text to the open text / thinking run, opening a new block when the kind changes.
void run_append(CompatState* st, const StreamSink* sink, u8 kind, const char* s, u32 len) {
    if (!len) return;
    if (st->run_block != NO_BLOCK && st->run_kind != kind) {
        emit_simple(sink, SEV_BLOCK_STOP, st->run_block);
        st->run_block = NO_BLOCK;
    }
    if (st->run_block == NO_BLOCK) {
        st->run_block = st->next_block++;
        st->run_kind = kind;
        StreamEvent e = {};
        e.kind = SEV_BLOCK_START;
        e.index = st->run_block;
        e.part_kind = kind;
        emit(sink, &e);
    }
    emit_text(sink, SEV_DELTA, st->run_block, s, len);
}

void on_tool_call(CompatState* st, const StreamSink* sink, u32 call, u32 pos) {
    const JsonDoc* d = &st->doc;
    u64 slot = pos;
    json_u64(d, json_get(d, call, "index"), &slot);     // some servers omit it: array position
    if (slot >= TOOL_SLOTS) return;
    const u32 fn = json_get(d, call, "function");
    if (st->tool_block[slot] == NO_BLOCK) {
        st->tool_block[slot] = st->next_block++;
        char gen[32];
        const char* id = json_str(d, json_get(d, call, "id"));
        if (!id[0]) {           // the result needs an id to point at
            snprintf(gen, sizeof(gen), "call_%u", st->tool_count);
            id = gen;
        }
        ++st->tool_count;
        StreamEvent e = {};
        e.kind = SEV_BLOCK_START;
        e.index = st->tool_block[slot];
        e.part_kind = PART_TOOL_CALL;
        e.id = id;
        e.name = json_str(d, json_get(d, fn, "name"));
        emit(sink, &e);
    }
    const u32 args = json_get(d, fn, "arguments");
    if (json_kind(d, args) == JSON_STRING) {
        u32 len;
        const char* s = get_str(d, fn, "arguments", &len);
        emit_text(sink, SEV_DELTA, st->tool_block[slot], s, len);
    } else if (json_kind(d, args) == JSON_OBJECT) {     // whole object instead of a string (seen on local servers)
        Vec<char> tmp = {};
        JsonWriter w;
        jw_init(&w, &tmp);
        anthropic_json_copy(&w, d, args);
        emit_text(sink, SEV_DELTA, st->tool_block[slot], tmp.data, tmp.count);
        vec_free(&tmp);
    }
}

u8 finish_reason(const char* s) {
    if (!strcmp(s, "length")) return STOP_MAX_TOKENS;
    if (!strcmp(s, "tool_calls") || !strcmp(s, "function_call")) return STOP_TOOL_USE;
    if (!strcmp(s, "content_filter")) return STOP_REFUSAL;
    return STOP_END;
}

void close_blocks(CompatState* st, const StreamSink* sink) {
    if (st->run_block != NO_BLOCK) emit_simple(sink, SEV_BLOCK_STOP, st->run_block);
    st->run_block = NO_BLOCK;
    for (u32& b : st->tool_block)
        if (b != NO_BLOCK) {
            emit_simple(sink, SEV_BLOCK_STOP, b);
            b = NO_BLOCK;
        }
}

void finish(CompatState* st, const StreamSink* sink) {
    close_blocks(st, sink);
    StreamEvent e = {};
    e.kind = SEV_STOP;
    e.stop = st->finish ? st->finish : STOP_END;
    emit(sink, &e);
    st->stopped = true;
}

void on_usage(const JsonDoc* d, u32 usage, const StreamSink* sink) {
    if (json_kind(d, usage) != JSON_OBJECT) return;
    StreamEvent e = {};
    e.kind = SEV_USAGE;
    const u64 prompt = get_u64(d, usage, "prompt_tokens");
    const u64 cached = get_u64(d, json_get(d, usage, "prompt_tokens_details"), "cached_tokens");
    e.usage.input = prompt > cached ? prompt - cached : 0;
    e.usage.cache_read = cached;
    e.usage.output = get_u64(d, usage, "completion_tokens");
    e.usage.reasoning = get_u64(d, json_get(d, usage, "completion_tokens_details"), "reasoning_tokens");
    emit(sink, &e);
}

}  // namespace

extern const u32 compat_stream_state_size = sizeof(CompatState);

void compat_stream_init(void* state) {
    CompatState* st = (CompatState*)state;
    memset(st, 0, sizeof(*st));
    st->run_block = NO_BLOCK;
    for (u32& b : st->tool_block) b = NO_BLOCK;
}

void compat_stream_free(void* state) {
    CompatState* st = (CompatState*)state;
    json_free(&st->doc);
    memset(st, 0, sizeof(*st));
}

void compat_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink) {
    CompatState* st = (CompatState*)state;
    if (st->stopped || st->failed) return;
    if (ev->data_len == 6 && !memcmp(ev->data, "[DONE]", 6)) {
        finish(st, sink);
        return;
    }
    if (!json_parse(&st->doc, ev->data, ev->data_len) || json_kind(&st->doc, 0) != JSON_OBJECT) return;
    const JsonDoc* d = &st->doc;
    const u32 err = json_get(d, 0, "error");
    if (err != JSON_NONE) {
        const char* msg = json_kind(d, err) == JSON_STRING ? json_str(d, err) : json_str(d, json_get(d, err, "message"));
        StreamEvent e = {};
        e.kind = SEV_ERROR;
        e.text = msg[0] ? msg : "stream error";
        e.len = (u32)strlen(e.text);
        emit(sink, &e);
        st->failed = true;
        return;
    }
    if (!st->started) {
        st->started = true;
        u32 len;
        StreamEvent e = {};
        e.kind = SEV_START;
        e.text = get_str(d, 0, "model", &len);
        e.len = len;
        e.id = json_str(d, json_get(d, 0, "id"));
        emit(sink, &e);
    }
    const u32 choices = json_get(d, 0, "choices");
    const JsonNode* cn = json_node(d, choices);
    if (cn && cn->kind == JSON_ARRAY && cn->first != JSON_NONE) {
        const u32 choice = cn->first;
        const u32 delta = json_get(d, choice, "delta");
        u32 len;
        const char* s = get_str(d, delta, "reasoning_content", &len);
        if (!len) s = get_str(d, delta, "reasoning", &len);
        run_append(st, sink, PART_THINKING, s, len);
        s = get_str(d, delta, "content", &len);
        run_append(st, sink, PART_TEXT, s, len);
        const u32 calls = json_get(d, delta, "tool_calls");
        if (json_kind(d, calls) == JSON_ARRAY) {
            u32 pos = 0;
            for (u32 c = json_node(d, calls)->first; c != JSON_NONE; c = json_node(d, c)->next) on_tool_call(st, sink, c, pos++);
        }
        const char* reason = json_str(d, json_get(d, choice, "finish_reason"));
        if (reason[0]) st->finish = finish_reason(reason);
    }
    on_usage(d, json_get(d, 0, "usage"), sink);
}

void compat_stream_end(void* state, const StreamSink* sink) {
    CompatState* st = (CompatState*)state;
    if (st->stopped || st->failed) return;
    if (st->finish) {           // finished but the server sent no [DONE]
        finish(st, sink);
        return;
    }
    StreamEvent e = {};
    e.kind = SEV_ERROR;
    e.text = "stream ended early";
    e.len = (u32)strlen(e.text);
    e.retryable = true;
    emit(sink, &e);
    st->failed = true;
}
