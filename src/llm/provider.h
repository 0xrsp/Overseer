#pragma once
// Provider adapters (DESIGN.md §6): one static row per provider API, all pure functions (no network, no Win32), so
// they are tested with golden request JSON and recorded SSE streams. The agent loop does the HTTP.
//
//     static const ProviderAdapter s_anthropic = { PROV_ANTHROPIC, "anthropic", ... };
//     PROVIDER_REGISTER(s_anthropic);
#include "zc/vec.h"
#include "llm/stream.h"
#include "zc/sse.h"

struct ToolSpec {
    const char* name;
    const char* description;
    const char* schema_json;        // JSON Schema object for the input ({"type":"object",...})
};

enum ReqFlags : u32 {
    REQ_WEB_SEARCH = 1,             // enable the provider's native web search tool
    REQ_NO_CACHE = 2,               // don't place prompt-cache breakpoints / keys
};

struct RequestOpts {
    const char* model;
    u8 effort;                      // Effort; EFF_DEFAULT = leave the parameter out
    u32 max_output;                 // 0 = the model's default from ModelCaps
    const char* system_cached;      // stable prefix: preamble + static environment + rules + skills index
    const char* system_rest;        // instructions (global + project + instruction files); cached with prefix; may be null
    const char* system_dynamic;     // volatile session info (date, live git status, scratch folder); sent uncached after breakpoint; may be null
    const ToolSpec* tools;
    u32 tool_count;
    u32 flags;                      // ReqFlags
    const char* cache_key;          // project-scoped OpenAI prompt_cache_key; may be null
};

struct ModelInfo {                  // one row of a provider's model list endpoint
    char id[96];
    char name[96];
    u32 context, max_output;        // 0 = not reported
};

struct ProviderAdapter {
    u8 provider;                    // Provider
    const char* id;                 // "anthropic"
    const char* name;               // "Anthropic"
    const char* default_base_url;   // "https://api.anthropic.com"

    // Request: URL path appended to the base URL (e.g. "/v1/messages", Gemini puts the model in it) and JSON body.
    // Streaming is always on. False when the transcript can't be expressed (message in `path`).
    bool (*build_request)(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
    // Auth + fixed headers for an API key: "Name: value\r\n" lines appended to `out` (content-type included).
    void (*auth_headers)(const char* api_key, Vec<char>* out);

    // Stream parsing. The caller owns a zeroed buffer of `stream_state_size` bytes per response.
    u32 stream_state_size;
    void (*stream_init)(void* state);
    void (*stream_free)(void* state);
    void (*stream_sse)(void* state, const SseEvent* ev, const StreamSink* sink);
    // End of the HTTP body: emits SEV_ERROR when the stream ended without a stop / error.
    void (*stream_end)(void* state, const StreamSink* sink);

    // Non-2xx response body → message + retryable (429, 5xx, overloaded). True when the body was understood.
    bool (*parse_error)(u32 http_status, const char* body, u32 len, char* msg, u32 cap, bool* retryable);

    // Model list: GET path (appended to the base URL) and its parser. Pagination: the parser may set `next`
    // (cap bytes, empty = done) to the path of the next page.
    const char* models_path;
    bool (*parse_models)(const char* json, u32 len, Vec<ModelInfo>* out, char* next, u32 next_cap);

    // Optional: turns the configured base URL (`base`, no trailing '/', in a buffer of `cap` bytes) into the prefix
    // request / model paths are appended to, in place (Gemini adds the API version, which differs between AI Studio
    // and Vertex AI). False when it doesn't fit. Null = the base URL is used as is.
    bool (*resolve_base)(char* base, u32 cap);

    // Optional: for a resolved base whose model list endpoint takes no API key (Vertex AI), a request that checks
    // the key and one `model` without spending tokens: POST `path` (appended to the base) with JSON `body`; 2xx =
    // offered, 404 = not offered there. The model list is then the capability table's rows that answer 2xx.
    // False / null = list the models with models_path.
    bool (*model_probe)(const char* base, const char* model, char* path, u32 path_cap, const char** body);
};

void provider_register(const ProviderAdapter* a);
const ProviderAdapter* provider_adapter(u8 provider);   // null when not registered
// The URL prefix requests go to: `configured` (null / "" = the adapter default) without trailing '/', then the
// adapter's resolve_base. False (out = "") when it doesn't fit in `cap`.
bool provider_base_url(const ProviderAdapter* a, const char* configured, char* out, u32 cap);

struct ProviderAutoReg { ProviderAutoReg(const ProviderAdapter* a) { provider_register(a); } };
#define PROVIDER_REGISTER(var) static ProviderAutoReg var##_autoreg(&var)
