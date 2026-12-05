// Anthropic Messages request writer: Transcript + RequestOpts → POST /v1/messages body (streaming).
// Docs read 2026-12-04: messages, thinking (adaptive / extended / disabled / between_tools), effort, prompt caching,
// web search tool, API version 2026-10-21 (no sampling parameters, no documents in assistant messages).
#include "zc/json.h"
#include "llm/models.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

void anthropic_json_copy(JsonWriter* w, const JsonDoc* d, u32 n);

namespace {

// Newest web search tool; "direct" calls only: dynamic filtering would run searches inside code execution
// (containers, nested blocks) and isn't accepted by models without programmatic tool calling.
constexpr const char* WEB_SEARCH_TYPE = "web_search_20260318";
constexpr u32 MAX_BREAKPOINTS = 4;

// How a model takes the `thinking` parameter. Unknown (newer) models are adaptive.
enum ThinkStyle : u8 {
    TS_ADAPTIVE,            // Claude 4.6+: thinking {adaptive, display summarized} + output_config.effort
    TS_EXTENDED_EFFORT,     // Opus 4.5: thinking {enabled, budget_tokens} + output_config.effort
    TS_EXTENDED,            // other Claude 4.5 and earlier: thinking {enabled, budget_tokens}, no effort parameter
};
struct ThinkRow { const char* prefix; u8 style; };
const ThinkRow s_think[] = {
    { "claude-opus-4-5", TS_EXTENDED_EFFORT },
    { "claude-haiku-4-5", TS_EXTENDED },
    { "claude-sonnet-4-5", TS_EXTENDED },
    { "claude-opus-4-1", TS_EXTENDED },
    { "claude-opus-4-0", TS_EXTENDED },
    { "claude-opus-4-2", TS_EXTENDED },     // claude-opus-4-20250514
    { "claude-sonnet-4-0", TS_EXTENDED },
    { "claude-sonnet-4-2", TS_EXTENDED },   // claude-sonnet-4-20250514
    { "claude-3", TS_EXTENDED },
};

u8 think_style(const char* model) {
    for (const ThinkRow& r : s_think)
        if (!strncmp(model, r.prefix, strlen(r.prefix))) return r.style;
    return TS_ADAPTIVE;
}

// Manual-mode thinking budget per effort (must stay ≥ 1024 and below max_tokens).
u32 think_budget(u8 effort) {
    switch (effort) {
        case EFF_MINIMAL:
        case EFF_LOW: return 4096;
        case EFF_MEDIUM: return 10000;
        case EFF_HIGH: return 24000;
        default: return 32000;
    }
}

enum BlockKind : u8 { BK_TEXT, BK_IMAGE, BK_DOC, BK_TOOL_RESULT, BK_THINKING, BK_REDACTED, BK_TOOL_USE, BK_SERVER };

struct BlockRef {
    u32 msg, part;
    u8 role, kind;
    bool cache;
};

bool blank(const char* s) {
    for (; *s; ++s)
        if (*s != ' ' && *s != '\t' && *s != '\n' && *s != '\r') return false;
    return true;
}

bool is_json_object(JsonDoc* d, const char* s) {
    return s[0] && json_parse(d, s, (u32)strlen(s)) && json_kind(d, 0) == JSON_OBJECT;
}

// Which block a part becomes; false when it isn't sent.
bool classify(const Transcript* t, const Part* p, u8 role, JsonDoc* scratch, u8* kind) {
    if (p->flags & PF_SERVER_TOOL) {
        if (role != ROLE_ASSISTANT || p->provider != PROV_ANTHROPIC || (p->flags & PF_PARTIAL)) return false;
        *kind = BK_SERVER;
        return is_json_object(scratch, tr_s(t, p->opaque));
    }
    switch (p->kind) {
        case PART_TEXT: *kind = BK_TEXT; return !blank(tr_s(t, p->text));
        case PART_THINKING:
            if (role != ROLE_ASSISTANT || p->provider != PROV_ANTHROPIC || !p->opaque) return false;
            if (p->flags & PF_REDACTED) { *kind = BK_REDACTED; return true; }
            *kind = BK_THINKING;
            return !(p->flags & PF_PARTIAL);        // a signature arrives just before the block closes
        case PART_TOOL_CALL: *kind = BK_TOOL_USE; return role == ROLE_ASSISTANT;
        case PART_TOOL_RESULT: *kind = BK_TOOL_RESULT; return role == ROLE_USER;
        case PART_IMAGE: *kind = BK_IMAGE; return role == ROLE_USER && p->data;
        case PART_DOCUMENT: *kind = BK_DOC; return role == ROLE_USER && p->data;
        default: return false;
    }
}

// A server result is replayed only after its call (an orphan result is a 400).
bool server_call_seen(const Transcript* t, const Vec<BlockRef>* refs, u32 msg, const char* id) {
    for (u32 i = refs->count; i-- > 0;) {
        const BlockRef& r = refs->data[i];
        if (r.msg != msg) break;
        const Part* q = tr_part(t, r.msg, r.part);
        if (r.kind == BK_SERVER && q->kind == PART_TOOL_CALL && !strcmp(tr_s(t, q->id), id)) return true;
    }
    return false;
}

// Tool ids must match ^[a-zA-Z0-9_-]+$; ids from other providers are mapped the same way on both sides.
void write_tool_id(JsonWriter* w, const char* id) {
    char buf[128];
    u32 n = 0;
    for (; *id && n + 1 < sizeof(buf); ++id) {
        const char c = *id;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        buf[n++] = ok ? c : '_';
    }
    buf[n] = 0;
    jw_str(w, n ? buf : "toolu_unknown");
}

void write_cache(JsonWriter* w) {
    jw_key(w, "cache_control");
    jw_obj_begin(w);
    jw_key(w, "type");
    jw_str(w, "ephemeral");
    jw_obj_end(w);
}

void write_source(JsonWriter* w, const char* media, const char* data) {
    jw_key(w, "source");
    jw_obj_begin(w);
    jw_key(w, "type");
    jw_str(w, "base64");
    jw_key(w, "media_type");
    jw_str(w, media);
    jw_key(w, "data");
    jw_str(w, data);
    jw_obj_end(w);
}

void write_block(JsonWriter* w, const Transcript* t, const BlockRef& r, JsonDoc* scratch) {
    const Part* p = tr_part(t, r.msg, r.part);
    if (r.kind == BK_SERVER) {      // verbatim (classify checked it parses as an object)
        json_parse(scratch, tr_s(t, p->opaque), (u32)strlen(tr_s(t, p->opaque)));
        anthropic_json_copy(w, scratch, 0);
        return;
    }
    jw_obj_begin(w);
    jw_key(w, "type");
    switch (r.kind) {
        case BK_TEXT:
            jw_str(w, "text");
            jw_key(w, "text");
            jw_str(w, tr_s(t, p->text));
            break;
        case BK_IMAGE:
            jw_str(w, "image");
            write_source(w, p->text ? tr_s(t, p->text) : "image/png", tr_s(t, p->data));
            break;
        case BK_DOC:
            jw_str(w, "document");
            write_source(w, p->text ? tr_s(t, p->text) : "application/pdf", tr_s(t, p->data));
            if (p->name) {
                jw_key(w, "title");
                jw_str(w, tr_s(t, p->name));
            }
            break;
        case BK_TOOL_RESULT:
            jw_str(w, "tool_result");
            jw_key(w, "tool_use_id");
            write_tool_id(w, tr_s(t, p->id));
            if (p->text) {
                jw_key(w, "content");
                jw_str(w, tr_s(t, p->text));
            }
            if (p->flags & PF_ERROR) {
                jw_key(w, "is_error");
                jw_bool(w, true);
            }
            break;
        case BK_THINKING:
            jw_str(w, "thinking");
            jw_key(w, "thinking");
            jw_str(w, tr_s(t, p->text));
            jw_key(w, "signature");
            jw_str(w, tr_s(t, p->opaque));
            break;
        case BK_REDACTED:
            jw_str(w, "redacted_thinking");
            jw_key(w, "data");
            jw_str(w, tr_s(t, p->opaque));
            break;
        case BK_TOOL_USE:
            jw_str(w, "tool_use");
            jw_key(w, "id");
            write_tool_id(w, tr_s(t, p->id));
            jw_key(w, "name");
            jw_str(w, tr_s(t, p->name));
            jw_key(w, "input");
            if (is_json_object(scratch, tr_s(t, p->args))) anthropic_json_copy(w, scratch, 0);
            else jw_raw(w, "{}", 2);
            break;
    }
    if (r.cache) write_cache(w);
    jw_obj_end(w);
}

// Parts that become blocks, in order; user runs get their tool results first (the API wants them before text).
bool collect_blocks(const Transcript* t, Vec<BlockRef>* refs, JsonDoc* scratch) {
    for (u32 m = 0; m < t->msgs.count; ++m) {
        const Msg* msg = &t->msgs.data[m];
        for (u32 i = 0; i < msg->part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            u8 kind;
            if (!classify(t, p, msg->role, scratch, &kind)) continue;
            if (kind == BK_SERVER && p->kind != PART_TOOL_CALL && p->id && !server_call_seen(t, refs, m, tr_s(t, p->id)))
                continue;
            if (!vec_push(refs, BlockRef{ m, i, msg->role, kind, false })) return false;
        }
    }
    Vec<BlockRef> tmp = {};
    for (u32 a = 0; a < refs->count;) {
        u32 b = a + 1;
        while (b < refs->count && refs->data[b].role == refs->data[a].role) ++b;
        if (refs->data[a].role == ROLE_USER) {
            tmp.count = 0;
            for (int pass = 0; pass < 2; ++pass)
                for (u32 i = a; i < b; ++i)
                    if ((refs->data[i].kind == BK_TOOL_RESULT) == (pass == 0)) vec_push(&tmp, refs->data[i]);
            if (tmp.count == b - a) memcpy(refs->data + a, tmp.data, (b - a) * sizeof(BlockRef));
        }
        a = b;
    }
    vec_free(&tmp);
    return true;
}

// Breakpoints on the last block of the last two user runs: the newest prefix gets written, the one the previous
// request wrote gets read even when a turn added more than the 20-block lookback.
void place_breakpoints(Vec<BlockRef>* refs, u32 budget) {
    for (u32 i = refs->count; i-- > 0 && budget;) {
        if (refs->data[i].role != ROLE_USER) continue;
        refs->data[i].cache = true;
        --budget;
        while (i > 0 && refs->data[i - 1].role == ROLE_USER) --i;     // skip the rest of this run
    }
}

void write_thinking(JsonWriter* w, const RequestOpts* o, const ModelCaps* caps, u32 max_tokens) {
    const u8 eff = model_effort(caps, o->effort);
    const u8 style = think_style(o->model);
    if (eff == EFF_NONE) {      // only in effort_mask where one of the two "off" modes is accepted (models_anthropic.cpp)
        jw_key(w, "thinking");
        jw_obj_begin(w);
        jw_key(w, "type");
        jw_str(w, (caps->flags & MF_THINKING_OFF) ? "disabled" : "between_tools");
        jw_obj_end(w);
        return;
    }
    if (style == TS_ADAPTIVE) {
        jw_key(w, "thinking");
        jw_obj_begin(w);
        jw_key(w, "type");
        jw_str(w, "adaptive");
        jw_key(w, "display");
        jw_str(w, "summarized");
        jw_obj_end(w);
    } else if (eff != EFF_DEFAULT) {
        u32 budget = think_budget(eff);
        if (max_tokens > 2048 && budget > max_tokens - 1024) budget = max_tokens - 1024;
        if (max_tokens > 2048) {
            jw_key(w, "thinking");
            jw_obj_begin(w);
            jw_key(w, "type");
            jw_str(w, "enabled");
            jw_key(w, "budget_tokens");
            jw_u64(w, budget);
            jw_obj_end(w);
        }
    }
    if (eff != EFF_DEFAULT && eff >= EFF_LOW && style != TS_EXTENDED && caps->effort_kind == EK_ANTHROPIC) {
        jw_key(w, "output_config");
        jw_obj_begin(w);
        jw_key(w, "effort");
        jw_str(w, effort_id(eff));
        jw_obj_end(w);
    }
}

void write_tools(JsonWriter* w, const RequestOpts* o, bool cache, JsonDoc* scratch) {
    const bool web = (o->flags & REQ_WEB_SEARCH) != 0;
    if (!o->tool_count && !web) return;
    jw_key(w, "tools");
    jw_arr_begin(w);
    for (u32 i = 0; i < o->tool_count; ++i) {
        const ToolSpec* s = &o->tools[i];
        jw_obj_begin(w);
        jw_key(w, "name");
        jw_str(w, s->name);
        if (s->description && s->description[0]) {
            jw_key(w, "description");
            jw_str(w, s->description);
        }
        jw_key(w, "input_schema");
        if (s->schema_json && is_json_object(scratch, s->schema_json)) anthropic_json_copy(w, scratch, 0);
        else jw_raw(w, "{\"type\":\"object\"}", 17);
        if (cache && i + 1 == o->tool_count) write_cache(w);
        jw_obj_end(w);
    }
    if (web) {
        jw_obj_begin(w);
        jw_key(w, "type");
        jw_str(w, WEB_SEARCH_TYPE);
        jw_key(w, "name");
        jw_str(w, "web_search");
        jw_key(w, "allowed_callers");
        jw_arr_begin(w);
        jw_str(w, "direct");
        jw_arr_end(w);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

void write_system(JsonWriter* w, const RequestOpts* o, bool cache) {
    const char* parts[3] = {
        o->system_cached && o->system_cached[0] ? o->system_cached : nullptr,
        o->system_rest && o->system_rest[0] ? o->system_rest : nullptr,
        o->system_dynamic && o->system_dynamic[0] ? o->system_dynamic : nullptr,
    };
    if (!parts[0] && !parts[1] && !parts[2]) return;
    // Cache breakpoint on the last static block (system_rest if present, else system_cached); system_dynamic is uncached.
    const int cache_idx = parts[1] ? 1 : parts[0] ? 0 : -1;
    jw_key(w, "system");
    jw_arr_begin(w);
    for (int i = 0; i < 3; ++i) {
        if (!parts[i]) continue;
        jw_obj_begin(w);
        jw_key(w, "type");
        jw_str(w, "text");
        jw_key(w, "text");
        jw_str(w, parts[i]);
        if (cache && i == cache_idx) write_cache(w);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

void write_messages(JsonWriter* w, const Transcript* t, const Vec<BlockRef>* refs, JsonDoc* scratch) {
    jw_key(w, "messages");
    jw_arr_begin(w);
    for (u32 a = 0; a < refs->count;) {
        const u8 role = refs->data[a].role;
        jw_obj_begin(w);
        jw_key(w, "role");
        jw_str(w, role == ROLE_USER ? "user" : "assistant");
        jw_key(w, "content");
        jw_arr_begin(w);
        for (; a < refs->count && refs->data[a].role == role; ++a) write_block(w, t, refs->data[a], scratch);
        jw_arr_end(w);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

}  // namespace

// Re-serializes a parsed node (strings re-escaped, so the output is always valid UTF-8 JSON). Nesting the writer
// can't track any more becomes null.
void anthropic_json_copy(JsonWriter* w, const JsonDoc* d, u32 n) {
    const JsonNode* x = json_node(d, n);
    if (!x) { jw_null(w); return; }
    switch (x->kind) {
        case JSON_STRING: jw_str_n(w, d->strs.data + x->str, x->len); break;
        case JSON_NUMBER: jw_raw(w, d->strs.data + x->str, x->len); break;
        case JSON_TRUE: jw_bool(w, true); break;
        case JSON_FALSE: jw_bool(w, false); break;
        case JSON_ARRAY:
        case JSON_OBJECT: {
            if (w->depth >= 60) { jw_null(w); break; }
            const bool obj = x->kind == JSON_OBJECT;
            if (obj) jw_obj_begin(w);
            else jw_arr_begin(w);
            for (u32 c = x->first; c != JSON_NONE; c = json_node(d, c)->next) {
                if (obj) jw_key(w, json_key(d, c));
                anthropic_json_copy(w, d, c);
            }
            if (obj) jw_obj_end(w);
            else jw_arr_end(w);
            break;
        }
        default: jw_null(w); break;
    }
}

bool anthropic_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body) {
    if (!o->model || !o->model[0]) {
        snprintf(path, path_cap, "no model");
        return false;
    }
    snprintf(path, path_cap, "/v1/messages");
    ModelCaps scratch_caps;
    const ModelCaps* caps = model_caps(PROV_ANTHROPIC, o->model, &scratch_caps);
    u32 max_tokens = o->max_output ? o->max_output : caps->default_output;
    if (caps->max_output && max_tokens > caps->max_output) max_tokens = caps->max_output;
    if (!max_tokens) max_tokens = 4096;

    JsonDoc scratch = {};
    Vec<BlockRef> refs = {};
    if (!collect_blocks(t, &refs, &scratch)) {
        snprintf(path, path_cap, "out of memory");
        vec_free(&refs);
        json_free(&scratch);
        return false;
    }
    const bool cache = !(o->flags & REQ_NO_CACHE);
    const bool cache_tools = cache && o->tool_count > 0;
    const bool cache_system = cache && ((o->system_cached && o->system_cached[0]) || (o->system_rest && o->system_rest[0]));
    if (cache) {
        const u32 left = MAX_BREAKPOINTS - (cache_tools ? 1 : 0) - (cache_system ? 1 : 0);
        place_breakpoints(&refs, left < 2 ? left : 2);
    }

    JsonWriter w;
    jw_init(&w, body);
    jw_obj_begin(&w);
    jw_key(&w, "model");
    jw_str(&w, o->model);
    jw_key(&w, "max_tokens");
    jw_u64(&w, max_tokens);
    jw_key(&w, "stream");
    jw_bool(&w, true);
    write_thinking(&w, o, caps, max_tokens);
    write_tools(&w, o, cache_tools, &scratch);
    write_system(&w, o, cache_system);
    write_messages(&w, t, &refs, &scratch);
    jw_obj_end(&w);
    vec_free(&refs);
    json_free(&scratch);
    return true;
}
