// Anthropic Messages API adapter row (docs read 2026-12-04, API version 2026-10-21): auth headers, error bodies,
// model list. The request writer is in anthropic_request.cpp, the stream parser in anthropic_stream.cpp.
//
// Server tool blocks (web search, web fetch, code execution, MCP connector, ...) are stored as parts with
// PF_SERVER_TOOL and provider PROV_ANTHROPIC:
//   - `*_use` blocks (server_tool_use, mcp_tool_use) → PART_TOOL_CALL: id, name, args = input JSON (display);
//   - every other server block (web_search_tool_result, ...) → PART_TOOL_RESULT: id = tool_use_id, name = block
//     type, text = readable summary ("title — url" lines / "error: <code>"), PF_ERROR for error results;
//   - opaque = the complete block JSON as a non-streaming response would return it. The request writer replays
//     opaque verbatim (re-serialized) and skips server parts without it (stream cut before the block closed) and
//     results whose call wasn't replayed. Other providers must skip PF_SERVER_TOOL parts.
#include "core/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

bool anthropic_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
void anthropic_stream_init(void* state);
void anthropic_stream_free(void* state);
void anthropic_stream_sse(void* state, const SseEvent* ev, const StreamSink* sink);
void anthropic_stream_end(void* state, const StreamSink* sink);
extern const u32 anthropic_stream_state_size;

static constexpr const char* ANTHROPIC_VERSION = "2026-10-21";

static void anthropic_auth_headers(const char* api_key, Vec<char>* out) {
    if (api_key && api_key[0]) {
        buf_append(out, "x-api-key: ", 11);
        for (const char* s = api_key; *s; ++s)      // never let a pasted key inject header lines
            if ((u8)*s > 0x20 && *s != 0x7F) buf_append(out, s, 1);
        buf_append(out, "\r\n", 2);
    }
    buf_printf(out, "anthropic-version: %s\r\ncontent-type: application/json\r\n", ANTHROPIC_VERSION);
}

static bool status_retryable(u32 status) {
    return status == 408 || status == 429 || status == 500 || status == 502 || status == 503 || status == 504 || status == 529;
}

// Copies printable text into msg (control characters become spaces), bounded.
static void copy_msg(char* msg, u32 cap, const char* s, u32 len) {
    u32 n = 0;
    for (u32 i = 0; i < len && n + 1 < cap; ++i) msg[n++] = (u8)s[i] < 0x20 ? ' ' : s[i];
    msg[n] = 0;
}

static bool anthropic_parse_error(u32 http_status, const char* body, u32 len, char* msg, u32 cap, bool* retryable) {
    if (!cap) return false;
    msg[0] = 0;
    *retryable = status_retryable(http_status);
    JsonDoc d = {};
    bool ok = false;
    if (body && len && json_parse(&d, body, len)) {
        const u32 err = json_get(&d, 0, "error");
        const char* type = json_str(&d, json_get(&d, err, "type"));
        const char* text = json_str(&d, json_get(&d, err, "message"));
        if (type[0] || text[0]) {
            ok = true;
            char tmp[1024];
            snprintf(tmp, sizeof(tmp), "%s%s%s", type, type[0] && text[0] ? ": " : "", text);
            copy_msg(msg, cap, tmp, (u32)strlen(tmp));
            if (!strcmp(type, "overloaded_error") || !strcmp(type, "api_error") || !strcmp(type, "timeout_error") ||
                !strcmp(type, "rate_limit_error"))
                *retryable = true;
            // A monthly spend cap is a 429 that keeps failing until access resumes.
            const u32 details = json_get(&d, err, "details");
            if (!strcmp(json_str(&d, json_get(&d, details, "error_code")), "enforced_spend_limit_reached")) *retryable = false;
        }
    }
    json_free(&d);
    if (!ok) {
        char head[64];
        snprintf(head, sizeof(head), "HTTP %u: ", http_status);
        const u32 hl = (u32)strlen(head);
        copy_msg(msg, cap, head, hl);
        if (body && hl + 1 < cap) copy_msg(msg + hl, cap - hl, body, len < 300 ? len : 300);
    }
    return ok;
}

static void copy_field(char* out, u32 cap, const char* s) {
    strncpy_s(out, cap, s, _TRUNCATE);
}

static bool anthropic_parse_models(const char* json, u32 len, Vec<ModelInfo>* out, char* next, u32 next_cap) {
    if (next_cap) next[0] = 0;
    JsonDoc d = {};
    if (!json || !json_parse(&d, json, len)) {
        json_free(&d);
        return false;
    }
    const u32 data = json_get(&d, 0, "data");
    bool ok = json_kind(&d, data) == JSON_ARRAY;
    if (ok) {
        for (u32 c = json_node(&d, data)->first; c != JSON_NONE; c = json_node(&d, c)->next) {
            const char* id = json_str(&d, json_get(&d, c, "id"));
            if (!id[0] || strlen(id) >= sizeof(ModelInfo::id)) continue;
            ModelInfo* m = vec_push(out);
            if (!m) break;
            copy_field(m->id, sizeof(m->id), id);
            const char* name = json_str(&d, json_get(&d, c, "display_name"));
            copy_field(m->name, sizeof(m->name), name[0] ? name : id);
            u64 v = 0;
            if (json_u64(&d, json_get(&d, c, "max_input_tokens"), &v)) m->context = v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)v;
            if (json_u64(&d, json_get(&d, c, "max_tokens"), &v)) m->max_output = v > 0xFFFFFFFFu ? 0xFFFFFFFFu : (u32)v;
        }
        bool more = false;
        const char* last = json_str(&d, json_get(&d, 0, "last_id"));
        if (json_bool(&d, json_get(&d, 0, "has_more"), &more) && more && last[0] && next_cap) {
            Vec<char> p = {};
            buf_append(&p, "/v1/models?limit=1000&after_id=", 31);
            for (const char* s = last; *s; ++s) {
                const char c = *s;
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
                    buf_append(&p, s, 1);
                else
                    buf_printf(&p, "%%%02X", (u8)c);
            }
            if (p.count < next_cap) memcpy(next, p.data, p.count + 1);    // too long: stop paging
            vec_free(&p);
        }
    }
    json_free(&d);
    return ok;
}

static ProviderAdapter s_anthropic = {
    PROV_ANTHROPIC, "anthropic", "Anthropic", "https://api.anthropic.com",
    anthropic_build_request, anthropic_auth_headers,
    anthropic_stream_state_size, anthropic_stream_init, anthropic_stream_free, anthropic_stream_sse, anthropic_stream_end,
    anthropic_parse_error,
    "/v1/models?limit=1000", anthropic_parse_models,
};
PROVIDER_REGISTER(s_anthropic);
