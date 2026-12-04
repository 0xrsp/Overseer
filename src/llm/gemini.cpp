// Gemini API adapter row (DESIGN.md §6). Uses streamGenerateContent (?alt=sse) rather than the Interactions API
// (read 2026-12-04): it serves every current text model (the Interactions model table lists a subset), returns
// thought signatures per part exactly as our transcript keeps them, and its schema is stable (the Interactions
// stateless format changed in May 2026). Request building is in gemini_request.cpp, parsing in gemini_stream.cpp.
#include "core/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

bool gem_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
void gem_stream_init(void* state);
void gem_stream_free(void* state);
void gem_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink);
void gem_stream_end(void* state, const StreamSink* sink);
bool gem_retryable_status(const char* status, u32 http);
extern const u32 g_gem_stream_state_size;

namespace {

void header(Vec<char>* out, const char* name, const char* value) {
    buf_append(out, name, (u32)strlen(name));
    buf_append(out, ": ", 2);
    for (const char* p = value ? value : ""; *p; ++p)
        if (*p != '\r' && *p != '\n' && *p != ' ' && *p != '\t') buf_append(out, p, 1);
    buf_append(out, "\r\n", 2);
}

void auth_headers(const char* api_key, Vec<char>* out) {
    header(out, "x-goog-api-key", api_key);
    header(out, "Content-Type", "application/json");
}

void excerpt(char* out, u32 cap, const char* body, u32 len) {
    u32 n = 0;
    for (u32 i = 0; i < len && n + 1 < cap && n < 200; ++i) {
        const char ch = body[i];
        out[n++] = (ch == '\r' || ch == '\n' || ch == '\t') ? ' ' : ((u8)ch < 0x20 ? '?' : ch);
    }
    out[n] = 0;
}

// {"error":{"code","message","status"}}, also wrapped in an array by non-SSE streaming responses.
bool parse_error(u32 status, const char* body, u32 len, char* msg, u32 cap, bool* retryable) {
    *retryable = gem_retryable_status("", status);
    JsonDoc d = {};
    bool ok = false;
    if (body && len && json_parse(&d, body, len)) {
        u32 root = 0;
        if (json_kind(&d, 0) == JSON_ARRAY) root = json_node(&d, 0)->first;
        const u32 err = json_get(&d, root, "error");
        if (json_kind(&d, err) == JSON_OBJECT) {
            const char* message = json_str(&d, json_get(&d, err, "message"));
            const char* st = json_str(&d, json_get(&d, err, "status"));
            *retryable = gem_retryable_status(st, status);
            if (st[0]) snprintf(msg, cap, "%s (%s)", message[0] ? message : "Gemini error", st);
            else snprintf(msg, cap, "%s", message[0] ? message : "Gemini error");
            ok = true;
        }
    }
    json_free(&d);
    if (!ok) {
        char ex[256];
        excerpt(ex, sizeof(ex), body ? body : "", body ? len : 0);
        snprintf(msg, cap, "HTTP %u%s%s", status, ex[0] ? ": " : "", ex);
    }
    return ok;
}

bool url_safe(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

// "/v1beta/models?pageSize=1000&pageToken=<percent-encoded token>"; empty when it doesn't fit.
void next_page_path(char* next, u32 cap, const char* token) {
    static const char prefix[] = "/v1beta/models?pageSize=1000&pageToken=";
    u32 n = (u32)strlen(prefix);
    if (n + 1 >= cap) { next[0] = 0; return; }
    memcpy(next, prefix, n);
    for (const char* p = token; *p; ++p) {
        if (n + 4 >= cap) { next[0] = 0; return; }
        if (url_safe(*p)) {
            next[n++] = *p;
        } else {
            static const char hex[] = "0123456789ABCDEF";
            next[n++] = '%';
            next[n++] = hex[((u8)*p) >> 4];
            next[n++] = hex[((u8)*p) & 15];
        }
    }
    next[n] = 0;
}

bool supports_generate(const JsonDoc* d, u32 model) {
    const u32 methods = json_get(d, model, "supportedGenerationMethods");
    if (json_kind(d, methods) != JSON_ARRAY) return false;
    for (u32 i = json_node(d, methods)->first; i != JSON_NONE; i = d->nodes.data[i].next)
        if (!strcmp(json_str(d, i), "generateContent") || !strcmp(json_str(d, i), "streamGenerateContent")) return true;
    return false;
}

bool parse_models(const char* json, u32 len, Vec<ModelInfo>* out, char* next, u32 next_cap) {
    if (next && next_cap) next[0] = 0;
    JsonDoc d = {};
    bool ok = false;
    if (json && len && json_parse(&d, json, len) && json_kind(&d, 0) == JSON_OBJECT) {
        ok = true;
        const u32 models = json_get(&d, 0, "models");
        if (json_kind(&d, models) == JSON_ARRAY) {
            for (u32 i = json_node(&d, models)->first; i != JSON_NONE && out->count < 4096; i = d.nodes.data[i].next) {
                const char* name = json_str(&d, json_get(&d, i, "name"));
                if (!strncmp(name, "models/", 7)) name += 7;
                if (!name[0] || !supports_generate(&d, i)) continue;
                ModelInfo* m = vec_push(out);
                if (!m) break;
                strncpy_s(m->id, name, _TRUNCATE);
                const char* display = json_str(&d, json_get(&d, i, "displayName"));
                strncpy_s(m->name, display[0] ? display : name, _TRUNCATE);
                u64 v = 0;
                if (json_u64(&d, json_get(&d, i, "inputTokenLimit"), &v)) m->context = v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)v;
                if (json_u64(&d, json_get(&d, i, "outputTokenLimit"), &v)) m->max_output = v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)v;
            }
        }
        const char* token = json_str(&d, json_get(&d, 0, "nextPageToken"));
        if (token[0] && next && next_cap) next_page_path(next, next_cap, token);
    }
    json_free(&d);
    return ok;
}

const ProviderAdapter s_gemini = {
    PROV_GOOGLE, "google", "Google Gemini", "https://generativelanguage.googleapis.com",
    gem_build_request, auth_headers,
    g_gem_stream_state_size, gem_stream_init, gem_stream_free, gem_stream_sse, gem_stream_end,
    parse_error,
    "/v1beta/models?pageSize=1000", parse_models,
};

}  // namespace

PROVIDER_REGISTER(s_gemini);
