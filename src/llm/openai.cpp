// OpenAI Responses adapter row (DESIGN.md §6): auth headers, error bodies, model list. Request building is in
// openai_request.cpp, stream parsing in openai_stream.cpp.
#include "core/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

bool oai_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
void oai_stream_init(void* state);
void oai_stream_free(void* state);
void oai_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink);
void oai_stream_end(void* state, const StreamSink* sink);
extern const u32 g_oai_stream_state_size;
void oai_bearer_headers(const char* token, Vec<char>* out);
bool oai_parse_error(u32 status, const char* body, u32 len, char* msg, u32 cap, bool* retryable);

namespace {

// "Name: value\r\n"; CR / LF / NUL in the value are dropped so a pasted key can't inject headers.
void header(Vec<char>* out, const char* name, const char* value) {
    buf_append(out, name, (u32)strlen(name));
    buf_append(out, ": ", 2);
    for (const char* p = value ? value : ""; *p; ++p)
        if (*p != '\r' && *p != '\n') buf_append(out, p, 1);
    buf_append(out, "\r\n", 2);
}

// Shared by API keys and Sign in with ChatGPT access tokens.
void bearer_headers(const char* token, Vec<char>* out) {
    Vec<char> v = {};
    const u32 n = token ? (u32)strlen(token) : 0;
    if (!vec_reserve(&v, n + 16)) return;      // reserved: no regrowth leaving copies of the token behind
    buf_append(&v, "Bearer ", 7);
    for (const char* p = token ? token : ""; *p; ++p)
        if (*p != ' ' && *p != '\t') buf_append(&v, p, 1);     // keys pasted with stray spaces
    header(out, "Authorization", v.data);
    header(out, "Content-Type", "application/json");
    for (volatile char* p = v.data; p && p < v.data + v.cap; ++p) *p = 0;     // pure module: no SecureZeroMemory
    vec_free(&v);
}

void auth_headers(const char* api_key, Vec<char>* out) { bearer_headers(api_key, out); }

// Copies a short printable excerpt of a body we didn't understand.
void excerpt(char* out, u32 cap, const char* body, u32 len) {
    u32 n = 0;
    for (u32 i = 0; i < len && n + 1 < cap && n < 200; ++i) {
        const char ch = body[i];
        out[n++] = (ch == '\r' || ch == '\n' || ch == '\t') ? ' ' : ((u8)ch < 0x20 ? '?' : ch);
    }
    out[n] = 0;
}

bool parse_error(u32 status, const char* body, u32 len, char* msg, u32 cap, bool* retryable) {
    *retryable = status == 429 || status >= 500;
    JsonDoc d = {};
    bool ok = false;
    if (body && len && json_parse(&d, body, len)) {
        const u32 err = json_get(&d, 0, "error");
        if (json_kind(&d, err) == JSON_OBJECT) {
            const char* message = json_str(&d, json_get(&d, err, "message"));
            const char* code = json_str(&d, json_get(&d, err, "code"));
            const char* type = json_str(&d, json_get(&d, err, "type"));
            if (!strcmp(code, "insufficient_quota") || !strcmp(type, "insufficient_quota")) *retryable = false;
            const char* tag = code[0] ? code : type;
            if (message[0] && tag[0]) snprintf(msg, cap, "%s (%s)", message, tag);
            else if (message[0] || tag[0]) snprintf(msg, cap, "%s (HTTP %u)", message[0] ? message : tag, status);
            ok = message[0] || tag[0];      // an empty error object: show the raw body below
        } else if (json_kind(&d, err) == JSON_STRING && json_str(&d, err)[0]) {
            snprintf(msg, cap, "%s (HTTP %u)", json_str(&d, err), status);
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

bool parse_models(const char* json, u32 len, Vec<ModelInfo>* out, char* next, u32 next_cap) {
    if (next && next_cap) next[0] = 0;          // GET /v1/models isn't paginated
    JsonDoc d = {};
    bool ok = false;
    if (json && len && json_parse(&d, json, len)) {
        const u32 data = json_get(&d, 0, "data");
        if (json_kind(&d, data) == JSON_ARRAY) {
            ok = true;
            for (u32 i = json_node(&d, data)->first; i != JSON_NONE && out->count < 4096; i = d.nodes.data[i].next) {
                const char* id = json_str(&d, json_get(&d, i, "id"));
                if (!id[0]) continue;
                ModelInfo* m = vec_push(out);
                if (!m) break;
                strncpy_s(m->id, id, _TRUNCATE);
                strncpy_s(m->name, id, _TRUNCATE);
            }
        }
    }
    json_free(&d);
    return ok;
}

const ProviderAdapter s_openai = {
    PROV_OPENAI, "openai", "OpenAI", "https://api.openai.com",
    oai_build_request, auth_headers,
    g_oai_stream_state_size, oai_stream_init, oai_stream_free, oai_stream_sse, oai_stream_end,
    parse_error,
    "/v1/models", parse_models,
};

}  // namespace

PROVIDER_REGISTER(s_openai);

// Shared with the ChatGPT plan variant (openai_chatgpt.cpp).
void oai_bearer_headers(const char* token, Vec<char>* out) { bearer_headers(token, out); }
bool oai_parse_error(u32 status, const char* body, u32 len, char* msg, u32 cap, bool* retryable) {
    return parse_error(status, body, len, msg, cap, retryable);
}
