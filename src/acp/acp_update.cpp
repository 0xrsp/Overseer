// session/update notifications and session configuration → AcpUpdate / AcpConfig / AcpModes / AcpModels.
#include "acp/acp_internal.h"
#include <string.h>

const char* acp_str(const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    return json_kind(d, n) == JSON_STRING ? json_str(d, n) : "";
}

static u32 str_len(const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    return json_kind(d, n) == JSON_STRING ? d->nodes.data[n].len : 0;
}

static u32 first(const JsonDoc* d, u32 arr) {
    return json_kind(d, arr) == JSON_ARRAY ? d->nodes.data[arr].first : JSON_NONE;
}

static u32 next(const JsonDoc* d, u32 n) {
    return d->nodes.data[n].next;
}

static void decode_content(const JsonDoc* d, u32 b, AcpContent* out) {
    *out = {};
    out->text = out->data = out->mime = out->uri = out->name = "";
    out->type = ACP_CONTENT_UNKNOWN;
    if (json_kind(d, b) != JSON_OBJECT) return;
    const char* type = acp_str(d, b, "type");
    out->mime = acp_str(d, b, "mimeType");
    out->uri = acp_str(d, b, "uri");
    if (!strcmp(type, "text")) {
        out->type = ACP_TEXT;
        out->text = acp_str(d, b, "text");
        out->text_len = str_len(d, b, "text");
    } else if (!strcmp(type, "image") || !strcmp(type, "audio")) {
        out->type = type[0] == 'i' ? ACP_IMAGE : ACP_AUDIO;
        out->data = acp_str(d, b, "data");
        out->data_len = str_len(d, b, "data");
    } else if (!strcmp(type, "resource_link")) {
        out->type = ACP_RESOURCE_LINK;
        out->name = acp_str(d, b, "name");
    } else if (!strcmp(type, "resource")) {
        out->type = ACP_RESOURCE;
        const u32 r = json_get(d, b, "resource");
        out->uri = acp_str(d, r, "uri");
        out->mime = acp_str(d, r, "mimeType");
        out->text = acp_str(d, r, "text");
        out->text_len = str_len(d, r, "text");
        out->data = acp_str(d, r, "blob");
        out->data_len = str_len(d, r, "blob");
    }
}

static u8 tool_kind(const char* k) {
    static const char* const names[] = { "other", "read", "edit", "delete", "move", "search", "execute", "think", "fetch", "switch_mode" };
    for (u32 i = 0; i < ARRAY_COUNT(names); ++i)
        if (!strcmp(k, names[i])) return (u8)i;
    return ACP_KIND_OTHER;
}

static u8 tool_status(const char* s) {
    if (!strcmp(s, "in_progress")) return ACP_TOOL_IN_PROGRESS;
    if (!strcmp(s, "completed")) return ACP_TOOL_COMPLETED;
    if (!strcmp(s, "failed")) return ACP_TOOL_FAILED;
    return ACP_TOOL_PENDING;
}

// Compact JSON of a node into `buf` (bounded); null when absent / null.
static const char* raw_json(const JsonDoc* d, u32 n, Vec<char>* buf, u32* len) {
    buf->count = 0;
    *len = 0;
    if (n == JSON_NONE || json_kind(d, n) == JSON_NULL) return nullptr;
    JsonWriter w;
    jw_init(&w, buf);
    jrpc_write_value(&w, d, n);
    if (!buf->count || buf->count > 4u * 1024 * 1024) return nullptr;
    *len = buf->count;
    return buf->data;
}

bool acp_decode_tool_call(AcpClient* c, const JsonDoc* d, u32 obj, bool update, AcpToolCall* out) {
    *out = {};
    out->id = acp_str(d, obj, "toolCallId");
    if (!*out->id) return false;
    AcpScratch* s = c->scratch;
    out->title = acp_str(d, obj, "title");
    out->name = acp_str(d, obj, "name");
    out->has_title = json_get(d, obj, "title") != JSON_NONE || !update;
    const u32 kind = json_get(d, obj, "kind");
    out->has_kind = json_kind(d, kind) == JSON_STRING || !update;
    out->kind = tool_kind(json_str(d, kind));
    const u32 status = json_get(d, obj, "status");
    out->has_status = json_kind(d, status) == JSON_STRING || !update;
    out->status = tool_status(json_str(d, status));
    const u32 content = json_get(d, obj, "content");
    out->has_content = json_kind(d, content) == JSON_ARRAY || !update;
    out->content = s->content;
    for (u32 e = first(d, content); e != JSON_NONE && out->content_count < ACP_MAX_TOOL_CONTENT; e = next(d, e)) {
        AcpToolContent* tc = &s->content[out->content_count];
        *tc = {};
        tc->path = tc->new_text = tc->terminal_id = "";
        decode_content(d, JSON_NONE, &tc->content);
        const char* type = acp_str(d, e, "type");
        if (!strcmp(type, "content")) {
            tc->type = ACP_TC_CONTENT;
            decode_content(d, json_get(d, e, "content"), &tc->content);
        } else if (!strcmp(type, "diff")) {
            tc->type = ACP_TC_DIFF;
            tc->path = acp_str(d, e, "path");
            const u32 old = json_get(d, e, "oldText");
            tc->old_text = json_kind(d, old) == JSON_STRING ? json_str(d, old) : nullptr;
            tc->old_len = tc->old_text ? d->nodes.data[old].len : 0;
            tc->new_text = acp_str(d, e, "newText");
            tc->new_len = str_len(d, e, "newText");
        } else if (!strcmp(type, "terminal")) {
            tc->type = ACP_TC_TERMINAL;
            tc->terminal_id = acp_str(d, e, "terminalId");
        } else {
            tc->type = ACP_TC_OTHER;
        }
        ++out->content_count;
    }
    const u32 locs = json_get(d, obj, "locations");
    out->has_locations = json_kind(d, locs) == JSON_ARRAY || !update;
    out->locations = s->locations;
    for (u32 e = first(d, locs); e != JSON_NONE && out->location_count < ACP_MAX_LOCATIONS; e = next(d, e)) {
        AcpLocation* l = &s->locations[out->location_count++];
        l->path = acp_str(d, e, "path");
        u64 line = 0;
        l->line = json_u64(d, json_get(d, e, "line"), &line) && line <= 0xFFFFFFFFu ? (u32)line : 0;
    }
    out->raw_input = raw_json(d, json_get(d, obj, "rawInput"), &s->raw_in, &out->raw_input_len);
    out->raw_output = raw_json(d, json_get(d, obj, "rawOutput"), &s->raw_out, &out->raw_output_len);
    return true;
}

static void copy(char* dst, u32 cap, const char* src) {
    strncpy_s(dst, cap, src, _TRUNCATE);
}

static void add_values(const JsonDoc* d, u32 arr, const char* group, AcpConfig* out, AcpConfigOption* o) {
    for (u32 v = first(d, arr); v != JSON_NONE; v = next(d, v)) {
        if (json_get(d, v, "options") != JSON_NONE) {       // a group
            add_values(d, json_get(d, v, "options"), acp_str(d, v, "group"), out, o);
            continue;
        }
        if (out->value_count >= ACP_MAX_VALUES || !*acp_str(d, v, "value")) continue;
        AcpSelectValue* sv = &out->values[out->value_count++];
        copy(sv->value, sizeof(sv->value), acp_str(d, v, "value"));
        copy(sv->name, sizeof(sv->name), acp_str(d, v, "name"));
        copy(sv->group, sizeof(sv->group), group);
        ++o->value_count;
    }
}

bool acp_decode_config(const JsonDoc* d, u32 arr, AcpConfig* out) {
    out->count = out->value_count = 0;
    if (json_kind(d, arr) != JSON_ARRAY) return false;
    for (u32 e = first(d, arr); e != JSON_NONE && out->count < ACP_MAX_CONFIG; e = next(d, e)) {
        const char* type = acp_str(d, e, "type");
        if (strcmp(type, "select") && strcmp(type, "boolean")) continue;      // unknown types are ignored (spec)
        if (!*acp_str(d, e, "id")) continue;
        AcpConfigOption* o = &out->options[out->count++];
        *o = {};
        copy(o->id, sizeof(o->id), acp_str(d, e, "id"));
        copy(o->name, sizeof(o->name), acp_str(d, e, "name"));
        copy(o->category, sizeof(o->category), acp_str(d, e, "category"));
        copy(o->type, sizeof(o->type), type);
        const u32 cur = json_get(d, e, "currentValue");
        if (json_kind(d, cur) == JSON_STRING) copy(o->current, sizeof(o->current), json_str(d, cur));
        json_bool(d, cur, &o->current_bool);
        o->first_value = out->value_count;
        add_values(d, json_get(d, e, "options"), "", out, o);
    }
    return true;
}

bool acp_decode_modes(const JsonDoc* d, u32 obj, AcpModes* out) {
    out->count = 0;
    out->current[0] = 0;
    if (json_kind(d, obj) != JSON_OBJECT) return false;
    copy(out->current, sizeof(out->current), acp_str(d, obj, "currentModeId"));
    for (u32 e = first(d, json_get(d, obj, "availableModes")); e != JSON_NONE && out->count < ACP_MAX_MODES; e = next(d, e)) {
        if (!*acp_str(d, e, "id")) continue;
        AcpMode* m = &out->modes[out->count++];
        copy(m->id, sizeof(m->id), acp_str(d, e, "id"));
        copy(m->name, sizeof(m->name), acp_str(d, e, "name"));
        copy(m->description, sizeof(m->description), acp_str(d, e, "description"));
    }
    return true;
}

bool acp_decode_models(const JsonDoc* d, u32 obj, AcpModels* out) {
    out->count = 0;
    out->current[0] = 0;
    if (json_kind(d, obj) != JSON_OBJECT) return false;
    copy(out->current, sizeof(out->current), acp_str(d, obj, "currentModelId"));
    for (u32 e = first(d, json_get(d, obj, "availableModels")); e != JSON_NONE && out->count < ACP_MAX_MODELS; e = next(d, e)) {
        if (!*acp_str(d, e, "modelId")) continue;
        AcpModel* m = &out->models[out->count++];
        copy(m->id, sizeof(m->id), acp_str(d, e, "modelId"));
        copy(m->name, sizeof(m->name), acp_str(d, e, "name"));
    }
    return true;
}

static bool number(const JsonDoc* d, u32 obj, const char* key, f64* out) {
    const JsonNode* n = json_node(d, json_get(d, obj, key));
    if (!n || n->kind != JSON_NUMBER || !(n->num == n->num)) return false;
    *out = n->num;
    return true;
}

bool acp_decode_rate_limit(const JsonDoc* d, u32 obj, AcpRateLimit* out) {
    *out = {};
    out->utilization = -1.0;
    if (json_kind(d, obj) != JSON_OBJECT) return false;
    const char* st = acp_str(d, obj, "status");
    if (!strcmp(st, "allowed")) out->status = ACP_LIMIT_ALLOWED;
    else if (!strcmp(st, "allowed_warning")) out->status = ACP_LIMIT_WARNING;
    else if (!strcmp(st, "rejected")) out->status = ACP_LIMIT_REJECTED;
    else return false;
    out->has = true;
    copy(out->type, sizeof(out->type), acp_str(d, obj, "rateLimitType"));
    f64 v;
    if (number(d, obj, "utilization", &v) && v >= 0.0 && v <= 1000.0) out->utilization = v;
    // resetsAt: epoch seconds (SDK); epoch ms accepted too. Bounded to years 2001..2200.
    if (number(d, obj, "resetsAt", &v) && v > 0.0) {
        const f64 ms = v < 1e11 ? v * 1000.0 : v;
        if (ms > 978307200000.0 && ms < 7258118400000.0) out->resets_ms = (u64)ms;
    }
    json_bool(d, json_get(d, obj, "isUsingOverage"), &out->overage);
    return true;
}

void acp_decode_turn_usage(const JsonDoc* d, u32 obj, AcpTurnUsage* out) {
    *out = {};
    const u32 u = json_get(d, obj, "usage");
    if (json_kind(d, u) != JSON_OBJECT) return;
    static const char* const KEYS[] = { "inputTokens", "outputTokens", "cachedReadTokens", "cachedWriteTokens", "totalTokens" };
    u64* fields[] = { &out->input, &out->output, &out->cache_read, &out->cache_write, &out->total };
    for (u32 i = 0; i < ARRAY_COUNT(KEYS); ++i) {
        u64 v = 0;
        if (json_u64(d, json_get(d, u, KEYS[i]), &v) && v < (1ull << 50)) {
            *fields[i] = v;
            out->has = true;
        }
    }
}

bool acp_decode_subagent(const JsonDoc* d, u32 upd, AcpSubagentUpdate* out) {
    *out = {};
    out->child_id = out->title = out->role = out->description = out->cwd = out->stop_reason = out->error = "";
    if (json_kind(d, upd) != JSON_OBJECT) return false;
    out->child_id = acp_str(d, upd, "sessionId");
    if (!*out->child_id) return false;
    out->title = acp_str(d, upd, "title");
    out->role = acp_str(d, upd, "role");
    out->description = acp_str(d, upd, "description");
    out->cwd = acp_str(d, upd, "cwd");
    const u32 st = json_get(d, upd, "state");
    if (json_kind(d, st) == JSON_OBJECT) {
        out->has_state = true;
        const char* s = acp_str(d, st, "state");
        if (!strcmp(s, "running")) out->state = ACP_SUB_RUNNING;
        else if (!strcmp(s, "requires_action")) out->state = ACP_SUB_REQUIRES_ACTION;
        else if (!strcmp(s, "idle")) out->state = ACP_SUB_IDLE;
        else if (!strcmp(s, "unknown")) out->state = ACP_SUB_UNKNOWN;
        out->stop_reason = acp_str(d, st, "stopReason");
        const u32 err = json_get(d, st, "error");
        if (json_kind(d, err) == JSON_OBJECT) out->error = acp_str(d, err, "message");
        else if (json_kind(d, err) == JSON_STRING) out->error = json_str(d, err);
    }
    return true;
}

void acp_on_update(AcpClient* c, const JsonDoc* d, u32 params) {
    if (!c->ev.on_update || !c->scratch) return;
    const u32 upd = json_get(d, params, "update");
    const char* kind = acp_str(d, upd, "sessionUpdate");
    AcpScratch* s = c->scratch;
    AcpUpdate u = {};
    u.session_id = acp_str(d, params, "sessionId");
    u.message_id = acp_str(d, upd, "messageId");
    u.mode_id = u.title = u.usage_model = "";
    u.rate.utilization = -1.0;
    decode_content(d, JSON_NONE, &u.content);
    if (!strcmp(kind, "user_message_chunk") || !strcmp(kind, "agent_message_chunk") || !strcmp(kind, "agent_thought_chunk")) {
        u.kind = kind[0] == 'u' ? ACP_UPD_USER_CHUNK : kind[6] == 'm' ? ACP_UPD_AGENT_CHUNK : ACP_UPD_THOUGHT_CHUNK;
        decode_content(d, json_get(d, upd, "content"), &u.content);
    } else if (!strcmp(kind, "tool_call") || !strcmp(kind, "tool_call_update")) {
        const bool update = kind[9] == '_';
        u.kind = update ? ACP_UPD_TOOL_CALL_UPDATE : ACP_UPD_TOOL_CALL;
        if (!acp_decode_tool_call(c, d, upd, update, &u.tool)) return;
    } else if (!strcmp(kind, "plan")) {
        u.kind = ACP_UPD_PLAN;
        u.plan = s->plan;
        for (u32 e = first(d, json_get(d, upd, "entries")); e != JSON_NONE && u.plan_count < ACP_MAX_PLAN; e = next(d, e))
            s->plan[u.plan_count++] = AcpPlanEntry{ acp_str(d, e, "content"), acp_str(d, e, "priority"), acp_str(d, e, "status") };
    } else if (!strcmp(kind, "available_commands_update")) {
        u.kind = ACP_UPD_COMMANDS;
        u.commands = s->commands;
        for (u32 e = first(d, json_get(d, upd, "availableCommands")); e != JSON_NONE && u.command_count < ACP_MAX_COMMANDS; e = next(d, e))
            s->commands[u.command_count++] = AcpCommand{ acp_str(d, e, "name"), acp_str(d, e, "description"),
                                                         acp_str(d, json_get(d, e, "input"), "hint") };
    } else if (!strcmp(kind, "current_mode_update")) {
        u.kind = ACP_UPD_MODE;
        u.mode_id = acp_str(d, upd, "currentModeId");
    } else if (!strcmp(kind, "config_option_update")) {
        u.kind = ACP_UPD_CONFIG;
        if (!acp_decode_config(d, json_get(d, upd, "configOptions"), &s->config)) return;
        u.config = &s->config;
    } else if (!strcmp(kind, "usage_update")) {
        u.kind = ACP_UPD_USAGE;
        u.has_used = json_u64(d, json_get(d, upd, "used"), &u.used);
        u.has_size = json_u64(d, json_get(d, upd, "size"), &u.size);
        const u32 meta = json_get(d, upd, "_meta");
        if (json_kind(d, meta) == JSON_OBJECT) {
            acp_decode_rate_limit(d, json_get(d, meta, "_claude/rateLimit"), &u.rate);
            u.usage_model = acp_str(d, meta, "_claude/model");
        }
        const u32 cost = json_get(d, upd, "cost");
        if (json_kind(d, cost) == JSON_OBJECT) {
            const JsonNode* amount = json_node(d, json_get(d, cost, "amount"));
            u.cost = amount && amount->kind == JSON_NUMBER ? amount->num : 0;
            u.currency = acp_str(d, cost, "currency");
        }
    } else if (!strcmp(kind, "session_info_update")) {
        u.kind = ACP_UPD_SESSION_INFO;
        u.title = acp_str(d, upd, "title");
    } else if (!strcmp(kind, "subagent_update")) {
        u.kind = ACP_UPD_SUBAGENT;
        if (!acp_decode_subagent(d, upd, &u.subagent)) return;
        acp_register_child(c, u.session_id, u.subagent.child_id, u.subagent.cwd);
    } else {
        return;     // unknown / capability-gated kinds we didn't advertise
    }
    c->ev.on_update(c->ev.user, &u);
}
