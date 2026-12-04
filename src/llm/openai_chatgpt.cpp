// OpenAI Responses adapter, ChatGPT plan variant (llm/openai_chatgpt.h). Read 2026-12-04 from
// developers.openai.com/siwc/token-sharing-open-source/{models-and-inference, errors-and-recovery, preview-limitations}.
#include "llm/openai_chatgpt.h"
#include "core/json.h"
#include <stdio.h>
#include <string.h>

bool oai_build_request_chatgpt(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
void oai_stream_init(void* state);
void oai_stream_free(void* state);
void oai_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink);
void oai_stream_end(void* state, const StreamSink* sink);
extern const u32 g_oai_stream_state_size;
void oai_bearer_headers(const char* token, Vec<char>* out);
bool oai_parse_error(u32 status, const char* body, u32 len, char* msg, u32 cap, bool* retryable);

namespace {

constexpr const char* USAGE_HINT = " Manage usage: https://chatgpt.com/settings/usage";

struct CodeRule {
    const char* code;
    bool retryable;
    const char* hint;           // appended to the message
};
const CodeRule RULES[] = {
    { "subscription_sharing_usage_limit_exceeded", false, USAGE_HINT },
    { "subscription_sharing_usage_unavailable", true, "" },
    { "subscription_sharing_user_unavailable", true, "" },
    { "subscription_sharing_user_not_eligible", false, " ChatGPT plan usage isn't available for this account or workspace." },
    { "subscription_sharing_unsupported_capability", false, "" },
    { "subscription_sharing_route_not_supported", false, "" },
    { "subscription_sharing_invalid_user", false, " Sign in again in the account manager." },
    { "chatpass_v2_scope_not_authorized", false, " Sign in again and allow ChatGPT plan usage." },
    { "chatpass_v2_invalid_authorization_context", false, " Sign in again and allow ChatGPT plan usage." },
};

void append(char* msg, u32 cap, const char* s) {
    const u32 n = (u32)strlen(msg);
    if (n + 1 < cap) snprintf(msg + n, cap - n, "%s", s);
}

bool parse_error(u32 status, const char* body, u32 len, char* msg, u32 cap, bool* retryable) {
    // Direct-route admission answers {"detail": "..."} (diagnostic text, no stable code).
    JsonDoc d = {};
    bool detail = false;
    if (body && len && json_parse(&d, body, len) && json_kind(&d, 0) == JSON_OBJECT &&
        json_kind(&d, json_get(&d, 0, "detail")) == JSON_STRING) {
        snprintf(msg, cap, "ChatGPT plan: %s (HTTP %u)", json_str(&d, json_get(&d, 0, "detail")), status);
        detail = true;
    }
    char code[96] = "";
    if (!detail && body && len && json_kind(&d, 0) == JSON_OBJECT) {
        const u32 err = json_get(&d, 0, "error");
        snprintf(code, sizeof(code), "%s", json_str(&d, json_get(&d, err, "code")));
    }
    json_free(&d);
    bool ok = detail;
    if (detail) *retryable = status == 503;     // routing temporarily unavailable: bounded backoff
    else ok = oai_parse_error(status, body, len, msg, cap, retryable);
    for (const CodeRule& r : RULES)
        if (!strcmp(code, r.code)) {
            *retryable = r.retryable;
            append(msg, cap, r.hint);
        }
    if (status == 401 && !code[0]) append(msg, cap, " The ChatGPT sign-in wasn't accepted; sign in again if it persists.");
    return ok;
}

// {"models":[{"slug","display_name","visibility",...}]}: only visibility "list", in the server's order. A plain
// {"data":[{"id"}]} list is accepted too.
bool parse_models(const char* json, u32 len, Vec<ModelInfo>* out, char* next, u32 next_cap) {
    if (next && next_cap) next[0] = 0;
    JsonDoc d = {};
    bool ok = false;
    if (json && len && json_parse(&d, json, len) && json_kind(&d, 0) == JSON_OBJECT) {
        const u32 models = json_get(&d, 0, "models");
        const u32 data = json_get(&d, 0, "data");
        const bool plan = json_kind(&d, models) == JSON_ARRAY;
        const u32 arr = plan ? models : data;
        if (json_kind(&d, arr) == JSON_ARRAY) {
            ok = true;
            for (u32 i = json_node(&d, arr)->first; i != JSON_NONE && out->count < 4096; i = d.nodes.data[i].next) {
                const char* id = json_str(&d, json_get(&d, i, plan ? "slug" : "id"));
                if (!id[0]) continue;
                const u32 vis = json_get(&d, i, "visibility");
                if (plan && json_kind(&d, vis) == JSON_STRING && strcmp(json_str(&d, vis), "list") != 0) continue;
                ModelInfo* m = vec_push(out);
                if (!m) break;
                const char* name = json_str(&d, json_get(&d, i, "display_name"));
                strncpy_s(m->id, id, _TRUNCATE);
                strncpy_s(m->name, name[0] ? name : id, _TRUNCATE);
                u64 ctx = 0;
                if (json_u64(&d, json_get(&d, i, "context_window"), &ctx) && ctx < 0xFFFFFFFFull) m->context = (u32)ctx;
            }
        }
    }
    json_free(&d);
    return ok;
}

const ProviderAdapter s_openai_chatgpt = {
    PROV_OPENAI, "openai-chatgpt", "ChatGPT plan", "https://api.openai.com",
    oai_build_request_chatgpt, oai_bearer_headers,
    g_oai_stream_state_size, oai_stream_init, oai_stream_free, oai_stream_sse, oai_stream_end,
    parse_error,
    "/v1/models", parse_models,
};

}  // namespace

const ProviderAdapter* openai_chatgpt_adapter() { return &s_openai_chatgpt; }
