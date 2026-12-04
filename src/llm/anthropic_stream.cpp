// Anthropic Messages stream parser (docs read 2026-12-04): message_start → content blocks (start / delta / stop) →
// message_delta → message_stop, plus ping and error events. Unknown events and delta types are ignored.
// Server tool blocks are kept as raw JSON for replay (anthropic.cpp explains the part layout).
#include "core/json.h"
#include "llm/provider.h"
#include <string.h>

void anthropic_json_copy(JsonWriter* w, const JsonDoc* d, u32 n);

namespace {

constexpr u32 OPEN_MAX = 8;                     // server blocks open at once (they never interleave in practice)
constexpr u32 RAW_MAX = 8u * 1024 * 1024;       // raw JSON kept per server block

struct ServerBlock {
    u32 index;
    bool used;
    bool tool_use;          // `*_use` block: its input arrives as input_json_delta
    bool got_delta;
    bool broken;            // over the size limit: no raw JSON, the part won't be replayed
    Vec<char> raw;          // tool use: "{members except input"; result: the whole block
    Vec<char> input;        // tool use: input JSON (start block's, replaced by the deltas)
};

struct AnState {
    JsonDoc doc;
    u8 stop;
    bool started, stopped, failed;
    ServerBlock open[OPEN_MAX];
};

void emit(const StreamSink* sink, StreamEvent* e) { sink_emit(sink, e); }

void emit_text(const StreamSink* sink, u8 kind, u32 index, const char* s, u32 len) {
    if (!len) return;
    StreamEvent e = {};
    e.kind = kind;
    e.index = index;
    e.text = s;
    e.len = len;
    emit(sink, &e);
}

void emit_error(const StreamSink* sink, const char* msg, u32 status, bool retryable) {
    StreamEvent e = {};
    e.kind = SEV_ERROR;
    e.text = msg;
    e.len = (u32)strlen(msg);
    e.status = status;
    e.retryable = retryable;
    emit(sink, &e);
}

u32 get_u32(const JsonDoc* d, u32 obj, const char* key) {
    u64 v = 0;
    if (!json_u64(d, json_get(d, obj, key), &v)) return 0;
    return v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)v;
}

u64 get_u64(const JsonDoc* d, u32 obj, const char* key) {
    u64 v = 0;
    return json_u64(d, json_get(d, obj, key), &v) ? v : 0;
}

// The string member's text and length (strings may hold escaped NULs: use the node length).
const char* get_str(const JsonDoc* d, u32 obj, const char* key, u32* len) {
    const u32 n = json_get(d, obj, key);
    const JsonNode* x = json_node(d, n);
    if (!x || x->kind != JSON_STRING) { *len = 0; return ""; }
    *len = x->len;
    return d->strs.data + x->str;
}

void emit_usage(const StreamSink* sink, const JsonDoc* d, u32 usage) {
    if (json_kind(d, usage) != JSON_OBJECT) return;
    StreamEvent e = {};
    e.kind = SEV_USAGE;
    e.usage.input = get_u64(d, usage, "input_tokens");
    e.usage.output = get_u64(d, usage, "output_tokens");
    e.usage.cache_write = get_u64(d, usage, "cache_creation_input_tokens");
    e.usage.cache_read = get_u64(d, usage, "cache_read_input_tokens");
    emit(sink, &e);
}

u8 stop_reason(const char* s) {
    if (!strcmp(s, "tool_use")) return STOP_TOOL_USE;
    if (!strcmp(s, "max_tokens") || !strcmp(s, "model_context_window_exceeded")) return STOP_MAX_TOKENS;
    if (!strcmp(s, "refusal")) return STOP_REFUSAL;
    if (!strcmp(s, "pause_turn")) return STOP_PAUSE;
    return STOP_END;    // end_turn, stop_sequence, anything newer
}

bool ends_with(const char* s, const char* suffix) {
    const size_t n = strlen(s), m = strlen(suffix);
    return n >= m && !strcmp(s + n - m, suffix);
}

ServerBlock* find_open(AnState* st, u32 index) {
    for (ServerBlock& b : st->open)
        if (b.used && b.index == index) return &b;
    return nullptr;
}

ServerBlock* new_open(AnState* st, u32 index) {
    for (ServerBlock& b : st->open)
        if (!b.used) {
            b.used = true;
            b.index = index;
            b.tool_use = b.got_delta = b.broken = false;
            b.raw.count = b.input.count = 0;
            return &b;
        }
    return nullptr;
}

void append_bounded(ServerBlock* b, Vec<char>* v, const char* s, u32 len) {
    if (b->broken) return;
    if ((u64)v->count + len + 1 > RAW_MAX) {
        b->broken = true;
        return;
    }
    buf_append(v, s, len);
}

// Serializes node `n` into `out` (fresh writer).
void serialize(Vec<char>* out, const JsonDoc* d, u32 n) {
    JsonWriter w;
    jw_init(&w, out);
    anthropic_json_copy(&w, d, n);
}

// Readable text for a server tool result: "title — url" lines, or "error: <code>".
void result_summary(const JsonDoc* d, u32 block, Vec<char>* out, bool* error) {
    const u32 content = json_get(d, block, "content");
    const u8 k = json_kind(d, content);
    *error = false;
    if (k == JSON_OBJECT) {
        const char* code = json_str(d, json_get(d, content, "error_code"));
        const char* type = json_str(d, json_get(d, content, "type"));
        if (code[0] || ends_with(type, "_error")) {
            *error = true;
            buf_printf(out, "error: %.200s", code[0] ? code : type);
            return;
        }
        const char* url = json_str(d, json_get(d, content, "url"));
        if (url[0]) buf_printf(out, "%.2000s", url);
        return;
    }
    if (k != JSON_ARRAY) return;
    u32 lines = 0;
    for (u32 c = json_node(d, content)->first; c != JSON_NONE && lines < 50; c = json_node(d, c)->next) {
        const char* url = json_str(d, json_get(d, c, "url"));
        if (!url[0]) continue;
        const char* title = json_str(d, json_get(d, c, "title"));
        buf_printf(out, "%s%.300s%s%.2000s", out->count ? "\n" : "", title, title[0] ? " — " : "", url);
        ++lines;
    }
}

void on_block_start(AnState* st, const StreamSink* sink, u32 index, u32 cb) {
    const JsonDoc* d = &st->doc;
    const char* type = json_str(d, json_get(d, cb, "type"));
    StreamEvent e = {};
    e.kind = SEV_BLOCK_START;
    e.index = index;
    u32 len;
    if (!strcmp(type, "text")) {
        e.part_kind = PART_TEXT;
        emit(sink, &e);
        const char* s = get_str(d, cb, "text", &len);
        emit_text(sink, SEV_DELTA, index, s, len);
    } else if (!strcmp(type, "thinking")) {
        e.part_kind = PART_THINKING;
        emit(sink, &e);
        const char* s = get_str(d, cb, "thinking", &len);
        emit_text(sink, SEV_DELTA, index, s, len);
        s = get_str(d, cb, "signature", &len);
        emit_text(sink, SEV_OPAQUE, index, s, len);
    } else if (!strcmp(type, "redacted_thinking")) {
        e.part_kind = PART_THINKING;
        e.flags = PF_REDACTED;
        emit(sink, &e);
        const char* s = get_str(d, cb, "data", &len);
        emit_text(sink, SEV_OPAQUE, index, s, len);
    } else if (!strcmp(type, "tool_use")) {
        e.part_kind = PART_TOOL_CALL;
        e.id = json_str(d, json_get(d, cb, "id"));
        e.name = json_str(d, json_get(d, cb, "name"));
        emit(sink, &e);
        const u32 input = json_get(d, cb, "input");     // normally {} with the input in deltas
        if (json_kind(d, input) == JSON_OBJECT && json_node(d, input)->count) {
            Vec<char> tmp = {};
            serialize(&tmp, d, input);
            emit_text(sink, SEV_DELTA, index, tmp.data, tmp.count);
            vec_free(&tmp);
        }
    } else if (type[0]) {           // server tool block (server_tool_use, web_search_tool_result, mcp_*, ...)
        ServerBlock* b = new_open(st, index);
        const bool tool_use = ends_with(type, "_use");
        e.flags = PF_SERVER_TOOL;
        Vec<char> summary = {};
        if (tool_use) {
            e.part_kind = PART_TOOL_CALL;
            e.id = json_str(d, json_get(d, cb, "id"));
            e.name = json_str(d, json_get(d, cb, "name"));
        } else {
            bool error = false;
            result_summary(d, cb, &summary, &error);
            e.part_kind = PART_TOOL_RESULT;
            e.id = json_str(d, json_get(d, cb, "tool_use_id"));
            e.name = type;
            if (error) e.flags |= PF_ERROR;
        }
        emit(sink, &e);
        emit_text(sink, SEV_DELTA, index, summary.data, summary.count);
        vec_free(&summary);
        if (!b) return;     // too many open: shown but not replayable
        b->tool_use = tool_use;
        Vec<char> tmp = {};
        if (tool_use) {     // members except input now, input at stop
            JsonWriter w;
            jw_init(&w, &tmp);
            jw_obj_begin(&w);
            for (u32 c = json_node(d, cb)->first; c != JSON_NONE; c = json_node(d, c)->next) {
                if (!strcmp(json_key(d, c), "input")) continue;
                jw_key(&w, json_key(d, c));
                anthropic_json_copy(&w, d, c);
            }
            append_bounded(b, &b->raw, tmp.data, tmp.count);
            const u32 input = json_get(d, cb, "input");
            tmp.count = 0;
            if (json_kind(d, input) == JSON_OBJECT) {
                serialize(&tmp, d, input);
                append_bounded(b, &b->input, tmp.data, tmp.count);
                if (json_node(d, input)->count) emit_text(sink, SEV_DELTA, index, tmp.data, tmp.count);
            }
        } else {
            serialize(&tmp, d, cb);
            append_bounded(b, &b->raw, tmp.data, tmp.count);
        }
        vec_free(&tmp);
    }
    // a block without a type is malformed: ignored (its deltas find no block)
}

void on_block_delta(AnState* st, const StreamSink* sink, u32 index, u32 delta) {
    const JsonDoc* d = &st->doc;
    const char* type = json_str(d, json_get(d, delta, "type"));
    u32 len;
    if (!strcmp(type, "text_delta")) {
        const char* s = get_str(d, delta, "text", &len);
        emit_text(sink, SEV_DELTA, index, s, len);
    } else if (!strcmp(type, "thinking_delta")) {
        const char* s = get_str(d, delta, "thinking", &len);
        emit_text(sink, SEV_DELTA, index, s, len);
    } else if (!strcmp(type, "signature_delta")) {
        const char* s = get_str(d, delta, "signature", &len);
        emit_text(sink, SEV_OPAQUE, index, s, len);
    } else if (!strcmp(type, "input_json_delta")) {
        const char* s = get_str(d, delta, "partial_json", &len);
        emit_text(sink, SEV_DELTA, index, s, len);
        if (ServerBlock* b = find_open(st, index); b && b->tool_use && len) {
            if (!b->got_delta) b->input.count = 0;     // the deltas replace the start block's input
            b->got_delta = true;
            append_bounded(b, &b->input, s, len);
        }
    }
    // citations_delta and newer delta types: text only, ignored
}

// Server block closed: the complete block JSON becomes the part's opaque.
void finish_server_block(AnState* st, const StreamSink* sink, ServerBlock* b) {
    if (!b->broken) {
        Vec<char> out = {};
        if (b->tool_use) {
            buf_append(&out, b->raw.data, b->raw.count);
            if (out.count > 1) buf_append(&out, ",", 1);
            buf_append(&out, "\"input\":", 8);
            const bool valid = b->input.count && json_parse(&st->doc, b->input.data, b->input.count) &&
                               json_kind(&st->doc, 0) == JSON_OBJECT;
            if (valid) {
                JsonWriter w;
                jw_init(&w, &out);
                anthropic_json_copy(&w, &st->doc, 0);
            } else {
                buf_append(&out, "{}", 2);
            }
            buf_append(&out, "}", 1);
        } else {
            buf_append(&out, b->raw.data, b->raw.count);
        }
        if (out.count) emit_text(sink, SEV_OPAQUE, b->index, out.data, out.count);
        vec_free(&out);
    }
    b->used = false;
}

void on_error_event(AnState* st, const StreamSink* sink) {
    const JsonDoc* d = &st->doc;
    const u32 err = json_get(d, 0, "error");
    const char* type = json_str(d, json_get(d, err, "type"));
    const char* msg = json_str(d, json_get(d, err, "message"));
    // Status: what the same error carries as an HTTP response.
    u32 status = 0;
    if (!strcmp(type, "overloaded_error")) status = 529;
    else if (!strcmp(type, "api_error")) status = 500;
    else if (!strcmp(type, "rate_limit_error")) status = 429;
    else if (!strcmp(type, "timeout_error")) status = 504;
    else if (!strcmp(type, "invalid_request_error")) status = 400;
    char text[1024];
    strncpy_s(text, msg[0] ? msg : (type[0] ? type : "stream error"), _TRUNCATE);
    emit_error(sink, text, status, status == 529 || status == 500 || status == 429 || status == 504);
    st->failed = true;
}

}  // namespace

extern const u32 anthropic_stream_state_size = sizeof(AnState);

void anthropic_stream_init(void* state) { memset(state, 0, sizeof(AnState)); }

void anthropic_stream_free(void* state) {
    AnState* st = (AnState*)state;
    json_free(&st->doc);
    for (ServerBlock& b : st->open) {
        vec_free(&b.raw);
        vec_free(&b.input);
    }
    memset(st, 0, sizeof(*st));
}

void anthropic_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink) {
    AnState* st = (AnState*)state;
    if (st->stopped || st->failed) return;
    if (!json_parse(&st->doc, ev->data, ev->data_len) || json_kind(&st->doc, 0) != JSON_OBJECT) return;
    const JsonDoc* d = &st->doc;
    const char* type = json_str(d, json_get(d, 0, "type"));
    if (!type[0]) type = ev->event;
    const u32 index = get_u32(d, 0, "index");

    if (!strcmp(type, "message_start")) {
        if (st->started) return;
        st->started = true;
        const u32 msg = json_get(d, 0, "message");
        u32 len;
        StreamEvent e = {};
        e.kind = SEV_START;
        e.text = get_str(d, msg, "model", &len);
        e.len = len;
        e.id = json_str(d, json_get(d, msg, "id"));
        emit(sink, &e);
        emit_usage(sink, d, json_get(d, msg, "usage"));
    } else if (!strcmp(type, "content_block_start")) {
        on_block_start(st, sink, index, json_get(d, 0, "content_block"));
    } else if (!strcmp(type, "content_block_delta")) {
        on_block_delta(st, sink, index, json_get(d, 0, "delta"));
    } else if (!strcmp(type, "content_block_stop")) {
        if (ServerBlock* b = find_open(st, index)) finish_server_block(st, sink, b);
        StreamEvent e = {};
        e.kind = SEV_BLOCK_STOP;
        e.index = index;
        emit(sink, &e);
    } else if (!strcmp(type, "message_delta")) {
        const u32 delta = json_get(d, 0, "delta");
        const char* reason = json_str(d, json_get(d, delta, "stop_reason"));
        if (reason[0]) st->stop = stop_reason(reason);
        emit_usage(sink, d, json_get(d, 0, "usage"));
    } else if (!strcmp(type, "message_stop")) {
        StreamEvent e = {};
        e.kind = SEV_STOP;
        e.stop = st->stop ? st->stop : STOP_END;
        emit(sink, &e);
        st->stopped = true;
    } else if (!strcmp(type, "error")) {
        on_error_event(st, sink);
    }
    // ping and unknown events: nothing
}

void anthropic_stream_end(void* state, const StreamSink* sink) {
    AnState* st = (AnState*)state;
    if (st->stopped || st->failed) return;
    emit_error(sink, "stream ended early", 0, true);
    st->failed = true;
}
