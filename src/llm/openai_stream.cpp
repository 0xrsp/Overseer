// OpenAI Responses streaming events (read 2026-12-04) → StreamEvents. Every data: payload carries its `type`; block
// indices are output_index * 64 + content_index, so they are stable and unique within a response.
#include "core/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

void oai_stream_init(void* state);
void oai_stream_free(void* state);
void oai_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink);
void oai_stream_end(void* state, const StreamSink* sink);

namespace {

constexpr u32 SLOT = 64;                        // content indices per output item
constexpr u64 MAX_OUTPUT_INDEX = 1u << 20;      // larger output_index values are ignored (malformed)

struct OaiBlock {
    u32 index, output_index;
    u8 kind;
    bool open, got_delta;
};

struct OaiStream {
    JsonDoc doc;
    Vec<char> tmp;
    OaiBlock blocks[STREAM_MAX_BLOCKS];
    u32 count;
    bool started, done, any_call, refusal, text;
    char resp_id[128];
    char err[1024];
};

struct Ctx {
    OaiStream* s;
    const JsonDoc* d;
    const StreamSink* sink;
};

u32 get(const Ctx* c, u32 obj, const char* key) { return json_get(c->d, obj, key); }
const char* gets(const Ctx* c, u32 obj, const char* key) { return json_str(c->d, json_get(c->d, obj, key)); }
u64 getu(const Ctx* c, u32 obj, const char* key) {
    u64 v = 0;
    return json_u64(c->d, json_get(c->d, obj, key), &v) ? v : 0;
}

void emit(const Ctx* c, u8 kind, u32 index, const char* text = nullptr, u32 len = 0) {
    StreamEvent e = {};
    e.kind = kind;
    e.index = index;
    e.text = text;
    e.len = len;
    sink_emit(c->sink, &e);
}

void emit_str(const Ctx* c, u8 kind, u32 index, const char* s) {
    if (s && s[0]) emit(c, kind, index, s, (u32)strlen(s));
}

OaiBlock* find(OaiStream* s, u32 index) {
    for (u32 i = 0; i < s->count; ++i)
        if (s->blocks[i].index == index) return &s->blocks[i];
    return nullptr;
}

OaiBlock* open_block(const Ctx* c, u32 index, u32 output_index, u8 kind, u8 flags = 0, const char* id = nullptr,
                     const char* name = nullptr) {
    OaiStream* s = c->s;
    if (OaiBlock* b = find(s, index)) return b;
    if (s->count == STREAM_MAX_BLOCKS) return nullptr;
    OaiBlock* b = &s->blocks[s->count++];
    *b = {};
    b->index = index;
    b->output_index = output_index;
    b->kind = kind;
    b->open = true;
    StreamEvent e = {};
    e.kind = SEV_BLOCK_START;
    e.index = index;
    e.part_kind = kind;
    e.flags = flags;
    e.id = id;
    e.name = name;
    sink_emit(c->sink, &e);
    return b;
}

void delta(const Ctx* c, OaiBlock* b, const char* s, u32 len) {
    if (!b || !b->open || !len) return;
    emit(c, SEV_DELTA, b->index, s, len);
    b->got_delta = true;
}

void close_block(const Ctx* c, OaiBlock* b) {
    if (!b || !b->open) return;
    b->open = false;
    emit(c, SEV_BLOCK_STOP, b->index);
}

// Writes a parsed JSON value back out (tool arguments, web search actions).
void write_node(JsonWriter* w, const JsonDoc* d, u32 n) {
    const JsonNode* x = json_node(d, n);
    if (!x) { jw_null(w); return; }
    switch (x->kind) {
        case JSON_NULL: jw_null(w); break;
        case JSON_FALSE: jw_bool(w, false); break;
        case JSON_TRUE: jw_bool(w, true); break;
        case JSON_NUMBER: jw_raw(w, d->strs.data + x->str, x->len); break;
        case JSON_STRING: jw_str_n(w, d->strs.data + x->str, x->len); break;
        case JSON_ARRAY:
            jw_arr_begin(w);
            for (u32 i = x->first; i != JSON_NONE; i = d->nodes.data[i].next) write_node(w, d, i);
            jw_arr_end(w);
            break;
        default:
            jw_obj_begin(w);
            for (u32 i = x->first; i != JSON_NONE; i = d->nodes.data[i].next) {
                jw_key(w, json_key(d, i));
                write_node(w, d, i);
            }
            jw_obj_end(w);
            break;
    }
}

// Node `n` as JSON text in s->tmp.
void node_json(OaiStream* s, const JsonDoc* d, u32 n) {
    s->tmp.count = 0;
    JsonWriter w;
    jw_init(&w, &s->tmp);
    write_node(&w, d, n);
}

// output_index (+ content_index) → block index; false when out of range.
bool block_index(const Ctx* c, u32 ev, u32* index, u32* output_index) {
    u64 oi = 0;
    if (!json_u64(c->d, get(c, ev, "output_index"), &oi) || oi >= MAX_OUTPUT_INDEX) return false;
    u64 ci = getu(c, ev, "content_index");
    if (ci >= SLOT) ci = SLOT - 1;
    *output_index = (u32)oi;
    *index = (u32)(oi * SLOT + ci);
    return true;
}

void on_start(const Ctx* c, u32 resp) {
    OaiStream* s = c->s;
    if (s->started) return;
    s->started = true;
    strncpy_s(s->resp_id, gets(c, resp, "id"), _TRUNCATE);
    const char* model = gets(c, resp, "model");
    StreamEvent e = {};
    e.kind = SEV_START;
    e.text = model;
    e.len = (u32)strlen(model);
    e.id = s->resp_id[0] ? s->resp_id : nullptr;
    sink_emit(c->sink, &e);
}

void on_item_added(const Ctx* c, u32 ev) {
    u32 index, oi;
    if (!block_index(c, ev, &index, &oi)) return;
    const u32 item = get(c, ev, "item");
    const char* type = gets(c, item, "type");
    if (!strcmp(type, "reasoning")) {
        open_block(c, index, oi, PART_THINKING, 0, gets(c, item, "id"));
    } else if (!strcmp(type, "function_call")) {
        open_block(c, index, oi, PART_TOOL_CALL, 0, gets(c, item, "call_id"), gets(c, item, "name"));
    } else if (!strcmp(type, "web_search_call")) {
        open_block(c, index, oi, PART_TOOL_CALL, PF_SERVER_TOOL, gets(c, item, "id"), "web_search");
    }
    // messages open a block per content part (content_part.added / first delta)
}

void on_text_delta(const Ctx* c, u32 ev, bool refusal) {
    u32 index, oi;
    if (!block_index(c, ev, &index, &oi)) return;
    const u32 dn = get(c, ev, "delta");
    const JsonNode* n = json_node(c->d, dn);
    if (!n || n->kind != JSON_STRING) return;
    OaiBlock* b = open_block(c, index, oi, PART_TEXT, 0, gets(c, ev, "item_id"));
    if (!b || b->kind != PART_TEXT) return;
    if (refusal) c->s->refusal = true;
    else if (n->len) c->s->text = true;
    delta(c, b, c->d->strs.data + n->str, n->len);
}

// Deltas for an item-level block (reasoning summary / raw reasoning text / function call arguments).
void on_item_delta(const Ctx* c, u32 ev) {
    u32 index, oi;
    u64 o = 0;
    if (!json_u64(c->d, get(c, ev, "output_index"), &o) || o >= MAX_OUTPUT_INDEX) return;
    oi = (u32)o;
    index = oi * SLOT;
    const JsonNode* n = json_node(c->d, get(c, ev, "delta"));
    if (!n || n->kind != JSON_STRING) return;
    delta(c, find(c->s, index), c->d->strs.data + n->str, n->len);
}

void on_summary_part(const Ctx* c, u32 ev) {
    u64 o = 0;
    if (!json_u64(c->d, get(c, ev, "output_index"), &o) || o >= MAX_OUTPUT_INDEX) return;
    OaiBlock* b = find(c->s, (u32)o * SLOT);
    if (b && b->got_delta && getu(c, ev, "summary_index") > 0) delta(c, b, "\n\n", 2);
}

void on_item_done(const Ctx* c, u32 ev) {
    u32 index, oi;
    if (!block_index(c, ev, &index, &oi)) return;
    index = oi * SLOT;
    OaiStream* s = c->s;
    const u32 item = get(c, ev, "item");
    const char* type = gets(c, item, "type");
    if (!strcmp(type, "message")) {
        const u32 content = get(c, item, "content");
        const char* phase = gets(c, item, "phase");
        u32 ci = 0;
        for (u32 p = json_node(c->d, content) && json_kind(c->d, content) == JSON_ARRAY ? json_node(c->d, content)->first : JSON_NONE;
             p != JSON_NONE && ci < SLOT; p = c->d->nodes.data[p].next, ++ci) {
            const bool is_refusal = !strcmp(gets(c, p, "type"), "refusal");
            const char* text = gets(c, p, is_refusal ? "refusal" : "text");
            OaiBlock* b = find(s, index + ci);
            if (!b && !text[0]) continue;
            if (!b) b = open_block(c, index + ci, oi, PART_TEXT, 0, gets(c, item, "id"));
            if (!b || b->kind != PART_TEXT) continue;
            if (!b->got_delta) delta(c, b, text, (u32)strlen(text));
            if (is_refusal) s->refusal = true;
            else if (text[0]) s->text = true;
            if (b->open) emit_str(c, SEV_OPAQUE, b->index, phase);     // phase is replayed on the message
        }
        for (u32 i = 0; i < s->count; ++i)
            if (s->blocks[i].output_index == oi) close_block(c, &s->blocks[i]);
        return;
    }
    if (!strcmp(type, "reasoning")) {
        OaiBlock* b = open_block(c, index, oi, PART_THINKING, 0, gets(c, item, "id"));
        if (b && !b->got_delta) {       // summary only in the final item: take it from there
            const u32 sum = get(c, item, "summary");
            const JsonNode* sn = json_node(c->d, sum);
            for (u32 p = sn && sn->kind == JSON_ARRAY ? sn->first : JSON_NONE; p != JSON_NONE; p = c->d->nodes.data[p].next) {
                const char* text = gets(c, p, "text");
                if (!text[0]) continue;
                if (b->got_delta) delta(c, b, "\n\n", 2);
                delta(c, b, text, (u32)strlen(text));
            }
        }
        if (b && b->open) emit_str(c, SEV_OPAQUE, b->index, gets(c, item, "encrypted_content"));
        close_block(c, b);
    } else if (!strcmp(type, "function_call")) {
        OaiBlock* b = open_block(c, index, oi, PART_TOOL_CALL, 0, gets(c, item, "call_id"), gets(c, item, "name"));
        if (b && !b->got_delta) {
            const char* args = gets(c, item, "arguments");
            if (!args[0]) args = "{}";
            delta(c, b, args, (u32)strlen(args));
        }
        close_block(c, b);
        s->any_call = true;
    } else if (!strcmp(type, "web_search_call")) {
        // args = the action (display); opaque = the whole item, replayed verbatim (server tool convention)
        OaiBlock* b = open_block(c, index, oi, PART_TOOL_CALL, PF_SERVER_TOOL, gets(c, item, "id"), "web_search");
        if (b && b->open) {
            const u32 action = get(c, item, "action");
            if (json_kind(c->d, action) == JSON_OBJECT) {
                node_json(s, c->d, action);
                delta(c, b, s->tmp.data, s->tmp.count);
            }
            node_json(s, c->d, item);
            emit(c, SEV_OPAQUE, b->index, s->tmp.data, s->tmp.count);
        }
        close_block(c, b);
    }
}

void on_usage(const Ctx* c, u32 resp) {
    const u32 u = get(c, resp, "usage");
    if (json_kind(c->d, u) != JSON_OBJECT) return;
    const u32 in_d = get(c, u, "input_tokens_details");
    const u64 total = getu(c, u, "input_tokens");
    const u64 cached = getu(c, in_d, "cached_tokens");
    const u64 written = getu(c, in_d, "cache_write_tokens");
    StreamEvent e = {};
    e.kind = SEV_USAGE;
    e.usage.input = total > cached + written ? total - cached - written : 0;
    e.usage.cache_read = cached;
    e.usage.cache_write = written;
    e.usage.output = getu(c, u, "output_tokens");
    e.usage.reasoning = getu(c, get(c, u, "output_tokens_details"), "reasoning_tokens");
    sink_emit(c->sink, &e);
}

void emit_stop(const Ctx* c, u8 stop) {
    c->s->done = true;
    StreamEvent e = {};
    e.kind = SEV_STOP;
    e.stop = stop;
    sink_emit(c->sink, &e);
}

// ChatGPT plan usage (Sign in with ChatGPT) codes are listed in siwc "errors and recovery".
bool retryable_code(const char* code) {
    return !strcmp(code, "server_error") || !strcmp(code, "rate_limit_exceeded") || !strcmp(code, "overloaded") ||
           !strcmp(code, "subscription_sharing_usage_unavailable") || !strcmp(code, "subscription_sharing_user_unavailable");
}

// Error fields of `obj`, falling back to its nested "error" object (both shapes are seen on the `error` event).
const char* err_field(const Ctx* c, u32 obj, const char* key) {
    const char* v = gets(c, obj, key);
    return v[0] ? v : gets(c, get(c, obj, "error"), key);
}

// `obj` holds message / code; when neither is there, a printable excerpt of the raw event stands in so the user
// sees what the server actually said.
void emit_error(const Ctx* c, u32 obj, const SseEvent* ev) {
    OaiStream* s = c->s;
    s->done = true;
    const char* message = err_field(c, obj, "message");
    const char* code = err_field(c, obj, "code");
    if (!code[0]) code = gets(c, get(c, obj, "error"), "type");
    if (message[0] && code[0]) snprintf(s->err, sizeof(s->err), "%s (%s)", message, code);
    else if (message[0] || code[0]) snprintf(s->err, sizeof(s->err), "%s", message[0] ? message : code);
    else {
        u32 n = (u32)snprintf(s->err, sizeof(s->err), "OpenAI error without a message: ");
        for (u32 i = 0; i < ev->data_len && i < 400 && n + 1 < sizeof(s->err); ++i) {
            const char ch = ev->data[i];
            s->err[n++] = (ch == '\r' || ch == '\n' || ch == '\t') ? ' ' : ((u8)ch < 0x20 ? '?' : ch);
        }
        s->err[n] = 0;
    }
    if (!strcmp(code, "subscription_sharing_usage_limit_exceeded"))
        strncat_s(s->err, " Manage usage: https://chatgpt.com/settings/usage", _TRUNCATE);
    StreamEvent e = {};
    e.kind = SEV_ERROR;
    e.text = s->err;
    e.len = (u32)strlen(s->err);
    e.retryable = retryable_code(code);
    sink_emit(c->sink, &e);
}

}  // namespace

extern const u32 g_oai_stream_state_size = sizeof(OaiStream);

void oai_stream_init(void* state) { memset(state, 0, sizeof(OaiStream)); }

void oai_stream_free(void* state) {
    OaiStream* s = (OaiStream*)state;
    json_free(&s->doc);
    vec_free(&s->tmp);
}

void oai_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink) {
    OaiStream* s = (OaiStream*)state;
    if (s->done || !ev->data_len || !json_parse(&s->doc, ev->data, ev->data_len)) return;
    const Ctx c = { s, &s->doc, sink };
    const char* type = gets(&c, 0, "type");
    const u32 resp = get(&c, 0, "response");
    if (!strcmp(type, "response.created") || !strcmp(type, "response.in_progress") || !strcmp(type, "response.queued")) {
        on_start(&c, resp);
        return;
    }
    if (!strcmp(type, "error")) {
        emit_error(&c, 0, ev);
        return;
    }
    if (!s->started) on_start(&c, resp);    // tolerate a stream without response.created
    if (!strcmp(type, "response.output_item.added")) on_item_added(&c, 0);
    else if (!strcmp(type, "response.content_part.added")) {
        const char* pt = gets(&c, get(&c, 0, "part"), "type");
        u32 index, oi;
        if ((!strcmp(pt, "output_text") || !strcmp(pt, "refusal")) && block_index(&c, 0, &index, &oi))
            open_block(&c, index, oi, PART_TEXT, 0, gets(&c, 0, "item_id"));
    } else if (!strcmp(type, "response.output_text.delta")) on_text_delta(&c, 0, false);
    else if (!strcmp(type, "response.refusal.delta")) on_text_delta(&c, 0, true);
    else if (!strcmp(type, "response.reasoning_summary_text.delta") || !strcmp(type, "response.reasoning_text.delta") ||
             !strcmp(type, "response.function_call_arguments.delta"))
        on_item_delta(&c, 0);
    else if (!strcmp(type, "response.reasoning_summary_part.added")) on_summary_part(&c, 0);
    else if (!strcmp(type, "response.output_item.done")) on_item_done(&c, 0);
    else if (!strcmp(type, "response.completed")) {
        on_usage(&c, resp);
        emit_stop(&c, s->any_call ? STOP_TOOL_USE : (s->refusal && !s->text) ? STOP_REFUSAL : STOP_END);
    } else if (!strcmp(type, "response.incomplete")) {
        on_usage(&c, resp);
        const char* reason = gets(&c, get(&c, resp, "incomplete_details"), "reason");
        emit_stop(&c, !strcmp(reason, "content_filter") ? STOP_REFUSAL : STOP_MAX_TOKENS);
    } else if (!strcmp(type, "response.failed")) {
        on_usage(&c, resp);
        emit_error(&c, resp, ev);       // response.error.{message, code}
    }
}

void oai_stream_end(void* state, const StreamSink* sink) {
    OaiStream* s = (OaiStream*)state;
    if (s->done) return;
    s->done = true;
    StreamEvent e = {};
    e.kind = SEV_ERROR;
    e.text = "OpenAI stream ended before the response completed";
    e.len = (u32)strlen(e.text);
    e.retryable = true;
    sink_emit(sink, &e);
}
