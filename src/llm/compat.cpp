// OpenAI-compatible chat completions adapter row (Ollama, LM Studio, OpenRouter, vLLM, ...): auth header, error
// bodies, model list. Request writer: compat_request.cpp; stream parser: compat_stream.cpp.
// Thinking parts are display-only here (reasoning_content / reasoning are never sent back); provider server tool
// parts and documents are skipped.
#include "core/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

bool compat_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
void compat_stream_init(void* state);
void compat_stream_free(void* state);
void compat_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink);
void compat_stream_end(void* state, const StreamSink* sink);
extern const u32 compat_stream_state_size;

static void compat_auth_headers(const char* api_key, Vec<char>* out) {
    if (api_key && api_key[0]) {        // local servers take no key
        buf_append(out, "Authorization: Bearer ", 22);
        for (const char* s = api_key; *s; ++s)
            if ((u8)*s > 0x20 && *s != 0x7F) buf_append(out, s, 1);
        buf_append(out, "\r\n", 2);
    }
    buf_append(out, "content-type: application/json\r\n", 32);
}

static void copy_msg(char* msg, u32 cap, const char* s, u32 len) {
    u32 n = 0;
    for (u32 i = 0; i < len && n + 1 < cap; ++i) msg[n++] = (u8)s[i] < 0x20 ? ' ' : s[i];
    msg[n] = 0;
}

// {"error":{"message":..}}, {"error":"..."}, {"message":..} or plain text.
static bool compat_parse_error(u32 http_status, const char* body, u32 len, char* msg, u32 cap, bool* retryable) {
    if (!cap) return false;
    msg[0] = 0;
    *retryable = http_status == 408 || http_status == 429 || http_status >= 500;
    JsonDoc d = {};
    const char* text = "";
    if (body && len && json_parse(&d, body, len)) {
        const u32 err = json_get(&d, 0, "error");
        if (json_kind(&d, err) == JSON_STRING) text = json_str(&d, err);
        else text = json_str(&d, json_get(&d, err, "message"));
        if (!text[0]) text = json_str(&d, json_get(&d, 0, "message"));
    }
    bool ok = text[0] != 0;
    if (ok) {
        copy_msg(msg, cap, text, (u32)strlen(text));
    } else {
        char head[64];
        snprintf(head, sizeof(head), "HTTP %u%s", http_status, body && len ? ": " : "");
        const u32 hl = (u32)strlen(head);
        copy_msg(msg, cap, head, hl);
        if (body && hl + 1 < cap) copy_msg(msg + hl, cap - hl, body, len < 300 ? len : 300);
        ok = body && len;      // plain-text bodies are understood as the message
    }
    json_free(&d);
    return ok;
}

static bool compat_parse_models(const char* json, u32 len, Vec<ModelInfo>* out, char* next, u32 next_cap) {
    if (next_cap) next[0] = 0;
    JsonDoc d = {};
    bool ok = json && json_parse(&d, json, len);
    const u32 data = ok ? json_get(&d, 0, "data") : JSON_NONE;
    ok = ok && json_kind(&d, data) == JSON_ARRAY;
    if (ok) {
        for (u32 c = json_node(&d, data)->first; c != JSON_NONE; c = json_node(&d, c)->next) {
            const char* id = json_str(&d, json_get(&d, c, "id"));
            if (!id[0] || strlen(id) >= sizeof(ModelInfo::id)) continue;
            ModelInfo* m = vec_push(out);
            if (!m) break;
            strncpy_s(m->id, id, _TRUNCATE);
            strncpy_s(m->name, id, _TRUNCATE);
        }
    }
    json_free(&d);
    return ok;
}

static ProviderAdapter s_compat = {
    PROV_COMPAT, "compat", "OpenAI-compatible", "http://localhost:11434",
    compat_build_request, compat_auth_headers,
    compat_stream_state_size, compat_stream_init, compat_stream_free, compat_stream_sse, compat_stream_end,
    compat_parse_error,
    "/v1/models", compat_parse_models,
};
PROVIDER_REGISTER(s_compat);
