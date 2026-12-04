// Gemini streamGenerateContent?alt=sse (read 2026-12-04) → StreamEvents. Each data: payload is a whole
// GenerateContentResponse chunk. Text / thought parts continue one open block while the kind stays the same; a part
// carrying a thoughtSignature always gets a block of its own (signed parts must not be merged with others).
// functionCall / toolCall / toolResponse parts arrive whole: START + one DELTA (JSON) + STOP.
#include "core/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

void gem_stream_init(void* state);
void gem_stream_free(void* state);
void gem_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink);
void gem_stream_end(void* state, const StreamSink* sink);

namespace {

struct GemStream {
    JsonDoc doc;
    Vec<char> tmp;
    bool started, stopped, any_call;
    bool open, open_signed, open_has_text;
    u8 open_kind;
    u32 open_index, next_index, synth_calls;
    char resp_id[128];
    char id_buf[64];
    char err[1024];
};

struct Ctx {
    GemStream* s;
    const JsonDoc* d;
    const StreamSink* sink;
};

u32 get(const Ctx* c, u32 obj, const char* key) { return json_get(c->d, obj, key); }
const char* gets(const Ctx* c, u32 obj, const char* key) { return json_str(c->d, json_get(c->d, obj, key)); }
u64 getu(const Ctx* c, u32 obj, const char* key) {
    u64 v = 0;
    return json_u64(c->d, json_get(c->d, obj, key), &v) ? v : 0;
}
u32 first_child(const Ctx* c, u32 n, u8 kind) {
    const JsonNode* x = json_node(c->d, n);
    return x && x->kind == kind ? x->first : JSON_NONE;
}
u32 next_sibling(const Ctx* c, u32 n) { return c->d->nodes.data[n].next; }

void emit(const Ctx* c, u8 kind, u32 index, const char* text = nullptr, u32 len = 0) {
    StreamEvent e = {};
    e.kind = kind;
    e.index = index;
    e.text = text;
    e.len = len;
    sink_emit(c->sink, &e);
}

u32 block_start(const Ctx* c, u8 kind, u8 flags = 0, const char* id = nullptr, const char* name = nullptr) {
    StreamEvent e = {};
    e.kind = SEV_BLOCK_START;
    e.index = c->s->next_index++;
    e.part_kind = kind;
    e.flags = flags;
    e.id = id;
    e.name = name;
    sink_emit(c->sink, &e);
    return e.index;
}

void close_open(const Ctx* c) {
    GemStream* s = c->s;
    if (!s->open) return;
    s->open = false;
    emit(c, SEV_BLOCK_STOP, s->open_index);
}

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

// One DELTA with node `n` as JSON text ("{}" when it isn't an object).
void delta_json(const Ctx* c, u32 index, u32 n) {
    GemStream* s = c->s;
    s->tmp.count = 0;
    if (json_kind(c->d, n) == JSON_OBJECT) {
        JsonWriter w;
        jw_init(&w, &s->tmp);
        write_node(&w, c->d, n);
    } else {
        buf_append(&s->tmp, "{}", 2);
    }
    emit(c, SEV_DELTA, index, s->tmp.data, s->tmp.count);
}

void emit_signature(const Ctx* c, u32 index, const char* sig) {
    if (sig[0]) emit(c, SEV_OPAQUE, index, sig, (u32)strlen(sig));
}

void on_text(const Ctx* c, u32 part, const JsonNode* text, const char* sig) {
    GemStream* s = c->s;
    bool thought = false;
    json_bool(c->d, get(c, part, "thought"), &thought);
    const u8 kind = thought ? PART_THINKING : PART_TEXT;
    if (s->open && (s->open_kind != kind || s->open_signed || (sig[0] && s->open_has_text))) close_open(c);
    if (!s->open) {
        s->open = true;
        s->open_signed = s->open_has_text = false;
        s->open_kind = kind;
        s->open_index = block_start(c, kind);
    }
    if (text && text->len) {
        emit(c, SEV_DELTA, s->open_index, c->d->strs.data + text->str, text->len);
        s->open_has_text = true;
    }
    if (sig[0]) {
        emit_signature(c, s->open_index, sig);
        s->open_signed = true;
    }
}

void on_function_call(const Ctx* c, u32 fc, const char* sig) {
    GemStream* s = c->s;
    close_open(c);
    const char* id = gets(c, fc, "id");
    if (!id[0]) {       // calls without an id get one (never sent back: see gemini_request.cpp)
        snprintf(s->id_buf, sizeof(s->id_buf), "gemini_call_%u", s->synth_calls++);
        id = s->id_buf;
    }
    const char* name = gets(c, fc, "name");
    const u32 index = block_start(c, PART_TOOL_CALL, 0, id, name[0] ? name : "tool");
    delta_json(c, index, get(c, fc, "args"));
    emit_signature(c, index, sig);
    emit(c, SEV_BLOCK_STOP, index);
    s->any_call = true;
}

// toolCall / toolResponse: server-side tool context (Google Search with function calling on Gemini 3+).
// args / text = the call's args or the response (display); opaque = the whole part with its thoughtSignature,
// replayed verbatim (server tool convention).
void on_server_part(const Ctx* c, u32 part, u32 obj, bool call) {
    GemStream* s = c->s;
    close_open(c);
    const u32 index = block_start(c, call ? PART_TOOL_CALL : PART_TOOL_RESULT, PF_SERVER_TOOL, gets(c, obj, "id"),
                                  gets(c, obj, "toolType"));
    delta_json(c, index, get(c, obj, call ? "args" : "response"));
    s->tmp.count = 0;
    JsonWriter w;
    jw_init(&w, &s->tmp);
    write_node(&w, c->d, part);
    emit(c, SEV_OPAQUE, index, s->tmp.data, s->tmp.count);
    emit(c, SEV_BLOCK_STOP, index);
}

void on_parts(const Ctx* c, u32 parts) {
    for (u32 p = first_child(c, parts, JSON_ARRAY); p != JSON_NONE; p = next_sibling(c, p)) {
        if (json_kind(c->d, p) != JSON_OBJECT) continue;
        const char* sig = gets(c, p, "thoughtSignature");
        const u32 fc = get(c, p, "functionCall");
        const u32 tc = get(c, p, "toolCall");
        const u32 tr = get(c, p, "toolResponse");
        const JsonNode* text = json_node(c->d, get(c, p, "text"));
        if (json_kind(c->d, fc) == JSON_OBJECT) on_function_call(c, fc, sig);
        else if (json_kind(c->d, tc) == JSON_OBJECT) on_server_part(c, p, tc, true);
        else if (json_kind(c->d, tr) == JSON_OBJECT) on_server_part(c, p, tr, false);
        else if (text && text->kind == JSON_STRING) on_text(c, p, text, sig);
        else if (sig[0]) on_text(c, p, nullptr, sig);   // signature-only part
        // inlineData / executableCode / codeExecutionResult: not used by the agent loop
    }
}

void on_usage(const Ctx* c, u32 u) {
    if (json_kind(c->d, u) != JSON_OBJECT) return;
    const u64 prompt = getu(c, u, "promptTokenCount") + getu(c, u, "toolUsePromptTokenCount");
    const u64 cached = getu(c, u, "cachedContentTokenCount");
    const u64 thoughts = getu(c, u, "thoughtsTokenCount");
    StreamEvent e = {};
    e.kind = SEV_USAGE;
    e.usage.input = prompt > cached ? prompt - cached : 0;
    e.usage.cache_read = cached;
    e.usage.output = getu(c, u, "candidatesTokenCount") + thoughts;
    e.usage.reasoning = thoughts;
    sink_emit(c->sink, &e);
}

void emit_error(const Ctx* c, const char* message, u32 status, bool retryable) {
    GemStream* s = c->s;
    s->stopped = true;          // an open block stays open: committed as PF_PARTIAL
    snprintf(s->err, sizeof(s->err), "%s", message[0] ? message : "Gemini error");
    StreamEvent e = {};
    e.kind = SEV_ERROR;
    e.text = s->err;
    e.len = (u32)strlen(s->err);
    e.status = status;
    e.retryable = retryable;
    sink_emit(c->sink, &e);
}

void emit_stop(const Ctx* c, u8 stop) {
    close_open(c);
    c->s->stopped = true;
    StreamEvent e = {};
    e.kind = SEV_STOP;
    e.stop = stop;
    sink_emit(c->sink, &e);
}

bool in_list(const char* s, const char* const* list, u32 n) {
    for (u32 i = 0; i < n; ++i)
        if (!strcmp(s, list[i])) return true;
    return false;
}

void on_finish(const Ctx* c, const char* reason, const char* message) {
    static const char* const refusals[] = { "SAFETY", "RECITATION", "PROHIBITED_CONTENT", "BLOCKLIST", "SPII",
                                            "LANGUAGE", "IMAGE_SAFETY", "IMAGE_PROHIBITED_CONTENT", "IMAGE_RECITATION",
                                            "ESCALATION", "PUP_LIMITED_DISABLED" };
    static const char* const errors[] = { "MALFORMED_FUNCTION_CALL", "MISSING_THOUGHT_SIGNATURE", "UNEXPECTED_TOOL_CALL",
                                          "TOO_MANY_TOOL_CALLS", "MALFORMED_RESPONSE" };
    if (!strcmp(reason, "MAX_TOKENS") || !strcmp(reason, "CONTINUATION")) emit_stop(c, STOP_MAX_TOKENS);
    else if (in_list(reason, refusals, ARRAY_COUNT(refusals))) emit_stop(c, STOP_REFUSAL);
    else if (in_list(reason, errors, ARRAY_COUNT(errors))) {
        char msg[512];
        snprintf(msg, sizeof(msg), "Gemini stopped: %s%s%s", reason, message[0] ? ": " : "", message);
        emit_error(c, msg, 0, !strcmp(reason, "MALFORMED_FUNCTION_CALL") || !strcmp(reason, "MALFORMED_RESPONSE"));
    } else emit_stop(c, c->s->any_call ? STOP_TOOL_USE : STOP_END);
}

}  // namespace

extern const u32 g_gem_stream_state_size = sizeof(GemStream);

// Retryable gRPC statuses (docs "API errors"); RESOURCE_EXHAUSTED with 402 is a depleted prepay balance.
bool gem_retryable_status(const char* status, u32 http) {
    if (http == 402) return false;
    return http == 429 || http >= 500 || !strcmp(status, "RESOURCE_EXHAUSTED") || !strcmp(status, "UNAVAILABLE") ||
           !strcmp(status, "INTERNAL") || !strcmp(status, "DEADLINE_EXCEEDED");
}

void gem_stream_init(void* state) { memset(state, 0, sizeof(GemStream)); }

void gem_stream_free(void* state) {
    GemStream* s = (GemStream*)state;
    json_free(&s->doc);
    vec_free(&s->tmp);
}

void gem_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink) {
    GemStream* s = (GemStream*)state;
    if (!ev->data_len || !json_parse(&s->doc, ev->data, ev->data_len)) return;
    const Ctx c = { s, &s->doc, sink };
    u32 root = 0;
    if (json_kind(c.d, 0) == JSON_ARRAY) root = first_child(&c, 0, JSON_ARRAY);      // tolerate [ {...} ]
    if (json_kind(c.d, root) != JSON_OBJECT) return;
    const u32 err = get(&c, root, "error");
    if (json_kind(c.d, err) == JSON_OBJECT) {
        if (s->stopped) return;
        const u32 code = (u32)getu(&c, err, "code");
        emit_error(&c, gets(&c, err, "message"), code, gem_retryable_status(gets(&c, err, "status"), code));
        return;
    }
    if (!s->started) {
        s->started = true;
        strncpy_s(s->resp_id, gets(&c, root, "responseId"), _TRUNCATE);
        const char* model = gets(&c, root, "modelVersion");
        StreamEvent e = {};
        e.kind = SEV_START;
        e.text = model;
        e.len = (u32)strlen(model);
        e.id = s->resp_id[0] ? s->resp_id : nullptr;
        sink_emit(sink, &e);
    }
    const u32 cand = first_child(&c, get(&c, root, "candidates"), JSON_ARRAY);
    if (!s->stopped && cand != JSON_NONE) on_parts(&c, get(&c, get(&c, cand, "content"), "parts"));
    on_usage(&c, get(&c, root, "usageMetadata"));       // cumulative; may follow the finishing chunk
    if (s->stopped) return;
    const char* reason = cand != JSON_NONE ? gets(&c, cand, "finishReason") : "";
    if (reason[0] && strcmp(reason, "FINISH_REASON_UNSPECIFIED")) on_finish(&c, reason, gets(&c, cand, "finishMessage"));
    else if (cand == JSON_NONE && gets(&c, get(&c, root, "promptFeedback"), "blockReason")[0]) emit_stop(&c, STOP_REFUSAL);
}

void gem_stream_end(void* state, const StreamSink* sink) {
    GemStream* s = (GemStream*)state;
    if (s->stopped) return;
    s->stopped = true;          // an open block stays open: it is committed as PF_PARTIAL
    StreamEvent e = {};
    e.kind = SEV_ERROR;
    e.text = "Gemini stream ended without a finish reason";
    e.len = (u32)strlen(e.text);
    e.retryable = true;
    sink_emit(sink, &e);
}
