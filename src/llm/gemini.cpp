// Gemini API adapter row (DESIGN.md §6). Uses streamGenerateContent (?alt=sse) rather than the Interactions API
// (read 2026-12-04): it serves every current text model (the Interactions model table lists a subset), returns
// thought signatures per part exactly as our transcript keeps them, and its schema is stable (the Interactions
// stateless format changed in May 2026). Request building is in gemini_request.cpp, parsing in gemini_stream.cpp.
// Vertex AI serves the same request / stream format under another prefix: resolve_base picks it from the host, so an
// API key with base URL https://aiplatform[.<region>.rep].googleapis.com works. Vertex lists no models for a key:
// model_probe checks each known model with countTokens instead.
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
            // Vertex AI answers this both for an invalid key and for methods that take no key at all.
            if (strstr(message, "API keys are not supported by this API"))
                message = "Vertex AI didn't accept the API key: it isn't valid, or the request isn't one Vertex AI "
                          "takes keys for (only generating and counting tokens)";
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
        u32 i = 0;
        while (ex[i] == ' ') ++i;
        if (ex[i] == '<') snprintf(msg, cap, "HTTP %u: an HTML page, not an API response (is the base URL right?)", status);
        else snprintf(msg, cap, "HTTP %u%s%s", status, ex[0] ? ": " : "", ex);
    }
    return ok;
}

bool ends_with(const char* s, u32 n, const char* suffix) {
    const u32 k = (u32)strlen(suffix);
    return n >= k && !_strnicmp(s + n - k, suffix, k);
}

bool append(char* base, u32 cap, const char* tail) {
    const u32 n = (u32)strlen(base), k = (u32)strlen(tail);
    if (n + k >= cap) return false;
    memcpy(base + n, tail, k + 1);
    return true;
}

// Vertex AI hosts: aiplatform.googleapis.com, <region>-aiplatform.googleapis.com, aiplatform.<region>.rep.googleapis.com.
bool vertex_host(const char* host, u32 n) {
    if (!ends_with(host, n, ".googleapis.com")) return false;
    for (u32 i = 0; i + 10 <= n; ++i)
        if (!_strnicmp(host + i, "aiplatform", 10) && (i == 0 || host[i - 1] == '-')) return true;
    return false;
}

// A bare host gets the API version: Vertex AI (an API key = express mode) "/v1beta1/publishers/google", anything
// else (AI Studio, proxies) "/v1beta". A path naming the version / publisher is kept: ".../v1beta",
// ".../v1/projects/P/locations/L" (+ "/publishers/google").
bool resolve_base(char* base, u32 cap) {
    const char* scheme = strstr(base, "://");
    const char* host = scheme ? scheme + 3 : base;
    const char* path = strchr(host, '/');
    if (!path) path = host + strlen(host);
    const u32 host_n = (u32)(path - host), path_n = (u32)strlen(path);
    u32 port = host_n;                      // host without ":port"
    for (u32 i = 0; i < host_n; ++i)
        if (host[i] == ':') port = i;
    if (vertex_host(host, port)) {
        if (ends_with(path, path_n, "/publishers/google")) return true;
        return append(base, cap, path_n ? "/publishers/google" : "/v1beta1/publishers/google");
    }
    if (ends_with(path, path_n, "/v1beta") || ends_with(path, path_n, "/v1") || ends_with(path, path_n, "/v1alpha")) return true;
    return append(base, cap, "/v1beta");
}

bool url_safe(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

// Vertex AI takes an API key only for generateContent / streamGenerateContent / countTokens; listing or getting
// publisher models answers 401 "API keys are not supported by this API". Each endpoint offers its own models
// (2026-12-04: Gemini 4 only on aiplatform.us.rep, 3.1 Pro only on the global one), so every model is checked with
// countTokens, which is free.
bool model_probe(const char* base, const char* model, char* path, u32 path_cap, const char** body) {
    const char* scheme = strstr(base, "://");
    const char* host = scheme ? scheme + 3 : base;
    u32 n = 0;
    while (host[n] && host[n] != '/' && host[n] != ':') ++n;
    if (!vertex_host(host, n)) return false;
    for (const char* p = model; *p; ++p)
        if (!url_safe(*p)) return false;
    if ((u32)snprintf(path, path_cap, "/models/%s:countTokens", model) >= path_cap) return false;
    *body = "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"hi\"}]}]}";
    return true;
}

// "/models?pageSize=1000&pageToken=<percent-encoded token>"; empty when it doesn't fit.
void next_page_path(char* next, u32 cap, const char* token) {
    static const char prefix[] = "/models?pageSize=1000&pageToken=";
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

// Vertex AI publisher models ("publishers/google/models/<id>") carry no method list: Gemini chat models by name.
bool vertex_chat_model(const char* id) {
    return !strncmp(id, "gemini-", 7) && !strstr(id, "embedding") && !strstr(id, "-tts") && !strstr(id, "-image");
}

// AI Studio {"models":[...]} or Vertex AI {"publisherModels":[...]}.
bool parse_models(const char* json, u32 len, Vec<ModelInfo>* out, char* next, u32 next_cap) {
    if (next && next_cap) next[0] = 0;
    JsonDoc d = {};
    bool ok = false;
    if (json && len && json_parse(&d, json, len) && json_kind(&d, 0) == JSON_OBJECT) {
        ok = true;
        u32 models = json_get(&d, 0, "models");
        const bool vertex = json_kind(&d, models) != JSON_ARRAY;
        if (vertex) models = json_get(&d, 0, "publisherModels");
        if (json_kind(&d, models) == JSON_ARRAY) {
            for (u32 i = json_node(&d, models)->first; i != JSON_NONE && out->count < 4096; i = d.nodes.data[i].next) {
                const char* name = json_str(&d, json_get(&d, i, "name"));
                if (vertex && !strncmp(name, "publishers/google/", 18)) name += 18;
                if (!strncmp(name, "models/", 7)) name += 7;
                if (!name[0] || (vertex ? !vertex_chat_model(name) : !supports_generate(&d, i))) continue;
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
    "/models?pageSize=1000", parse_models,
    resolve_base,
    model_probe,
};

}  // namespace

PROVIDER_REGISTER(s_gemini);
