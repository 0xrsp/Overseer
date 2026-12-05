// Gemini generateContent request (streamGenerateContent?alt=sse, read 2026-12-04): the neutral transcript →
// `contents`. Thought-signature rules (docs "Thought signatures"):
// - every signature goes back on the exact part it came with (our parts are never merged across signatures);
// - Gemini 3+ validates the first functionCall of each step in the current turn: a call without a signature of
//   ours (other provider, or none received) gets the documented "skip_thought_signature_validator" dummy;
// - functionResponse needs the call's name: looked up by id in the transcript.
#include "zc/json.h"
#include "llm/models.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

bool gem_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);

namespace {

const char* const DUMMY_SIGNATURE = "skip_thought_signature_validator";
const char* const SYNTH_ID_PREFIX = "gemini_call_";      // ids we made up for calls that came without one (gemini_stream.cpp)

enum { NO_ROLE = -1 };

struct GemReq {
    JsonWriter w;
    const Transcript* t;
    JsonDoc doc;
    Vec<char> tmp;
    int role;               // role of the open content, NO_ROLE when none is open
    bool call_seen;         // a functionCall was written into the open model content
};

const char* str_or(const char* s, const char* fallback) { return s && s[0] ? s : fallback; }

void kv(JsonWriter* w, const char* k, const char* v) {
    jw_key(w, k);
    jw_str(w, v);
}

void raw_or(GemReq* r, const char* json, u8 kind, const char* fallback) {
    const u32 n = json ? (u32)strlen(json) : 0;
    if (n && json_parse(&r->doc, json, n) && json_kind(&r->doc, 0) == kind) jw_raw(&r->w, json, n);
    else jw_raw(&r->w, fallback, (u32)strlen(fallback));
}

bool synthesized(const char* id) { return !strncmp(id, SYNTH_ID_PREFIX, strlen(SYNTH_ID_PREFIX)); }

// Makes sure a content of `role` is open (consecutive messages of one role share a content).
void content_open(GemReq* r, int role) {
    JsonWriter* w = &r->w;
    if (r->role == role) return;
    if (r->role != NO_ROLE) {
        jw_arr_end(w);
        jw_obj_end(w);
    }
    jw_obj_begin(w);
    kv(w, "role", role == ROLE_USER ? "user" : "model");
    jw_key(w, "parts");
    jw_arr_begin(w);
    r->role = role;
    r->call_seen = false;
}

// Opens a part object inside a content of `role`.
void part_begin(GemReq* r, int role) {
    content_open(r, role);
    jw_obj_begin(&r->w);
}

// Tool call ids from other providers may hold characters the API rejects: [A-Za-z0-9_-], at most 64 bytes, applied
// the same way to calls and results.
void kv_id(JsonWriter* w, const char* k, const char* id) {
    char buf[65];
    u32 n = 0;
    for (; id[n] && n < 64; ++n) {
        const char c = id[n];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        buf[n] = ok ? c : '_';
    }
    buf[n] = 0;
    kv(w, k, buf);
}

void contents_end(GemReq* r) {
    if (r->role == NO_ROLE) return;
    jw_arr_end(&r->w);
    jw_obj_end(&r->w);
    r->role = NO_ROLE;
}

void signature(GemReq* r, const Part* p) {
    if (p->provider == PROV_GOOGLE && tr_s(r->t, p->opaque)[0]) kv(&r->w, "thoughtSignature", tr_s(r->t, p->opaque));
}

// Name of the client tool call `id`, searching back from message `m`.
const char* call_name(const Transcript* t, u32 m, const char* id) {
    while (m-- > 0) {
        const Msg* msg = &t->msgs.data[m];
        for (u32 i = msg->part_count; i-- > 0;) {
            const Part* p = tr_part(t, m, i);
            if (p->kind == PART_TOOL_CALL && !(p->flags & PF_SERVER_TOOL) && !strcmp(tr_s(t, p->id), id))
                return str_or(tr_s(t, p->name), "tool");
        }
    }
    return "tool";
}

void inline_data(GemReq* r, const Part* p, const char* fallback_type) {
    JsonWriter* w = &r->w;
    jw_key(w, "inlineData");
    jw_obj_begin(w);
    kv(w, "mimeType", str_or(tr_s(r->t, p->text), fallback_type));
    kv(w, "data", tr_s(r->t, p->data));
    jw_obj_end(w);
}

void write_user(GemReq* r, u32 m) {
    JsonWriter* w = &r->w;
    const Transcript* t = r->t;
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        switch (p->kind) {
            case PART_TEXT:
                if (!tr_s(t, p->text)[0]) break;
                part_begin(r, ROLE_USER);
                kv(w, "text", tr_s(t, p->text));
                jw_obj_end(w);
                break;
            case PART_IMAGE:
            case PART_DOCUMENT:
                if (!tr_s(t, p->data)[0]) break;
                part_begin(r, ROLE_USER);
                inline_data(r, p, p->kind == PART_IMAGE ? "image/png" : "application/pdf");
                jw_obj_end(w);
                break;
            case PART_TOOL_RESULT: {
                if (p->flags & PF_SERVER_TOOL) break;
                const char* id = tr_s(t, p->id);
                part_begin(r, ROLE_USER);
                jw_key(w, "functionResponse");
                jw_obj_begin(w);
                kv(w, "name", call_name(t, m, id));
                if (id[0] && !synthesized(id)) kv_id(w, "id", id);
                jw_key(w, "response");
                jw_obj_begin(w);
                kv(w, (p->flags & PF_ERROR) ? "error" : "output", tr_s(t, p->text));
                jw_obj_end(w);
                jw_obj_end(w);
                jw_obj_end(w);
                break;
            }
            default:
                break;
        }
    }
}

// Server-side tool context (toolCall / toolResponse parts of Gemini 3+ tool combination): opaque holds the whole
// part as received, thoughtSignature included; replayed verbatim.
void write_server_part(GemReq* r, const Part* p) {
    const char* json = tr_s(r->t, p->opaque);
    const u32 n = (u32)strlen(json);
    if (!n || !json_parse(&r->doc, json, n) || json_kind(&r->doc, 0) != JSON_OBJECT) return;
    content_open(r, ROLE_ASSISTANT);
    jw_raw(&r->w, json, n);
}

void write_model(GemReq* r, u32 m) {
    JsonWriter* w = &r->w;
    const Transcript* t = r->t;
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        const bool own = p->provider == PROV_GOOGLE;
        switch (p->kind) {
            case PART_TEXT:
            case PART_THINKING:
                if (p->kind == PART_THINKING && !own) break;        // foreign thinking is dropped
                if (!tr_s(t, p->text)[0] && !(own && tr_s(t, p->opaque)[0])) break;
                part_begin(r, ROLE_ASSISTANT);
                kv(w, "text", tr_s(t, p->text));
                if (p->kind == PART_THINKING) {
                    jw_key(w, "thought");
                    jw_bool(w, true);
                }
                signature(r, p);
                jw_obj_end(w);
                break;
            case PART_TOOL_CALL: {
                if (p->flags & PF_SERVER_TOOL) {
                    if (own) write_server_part(r, p);
                    break;
                }
                const char* id = tr_s(t, p->id);
                part_begin(r, ROLE_ASSISTANT);
                jw_key(w, "functionCall");
                jw_obj_begin(w);
                kv(w, "name", tr_s(t, p->name));
                jw_key(w, "args");
                raw_or(r, tr_s(t, p->args), JSON_OBJECT, "{}");
                if (id[0] && !synthesized(id)) kv_id(w, "id", id);
                jw_obj_end(w);
                if (own && tr_s(t, p->opaque)[0]) signature(r, p);
                else if (!r->call_seen) kv(w, "thoughtSignature", DUMMY_SIGNATURE);
                r->call_seen = true;
                jw_obj_end(w);
                break;
            }
            case PART_TOOL_RESULT:
                if (own && (p->flags & PF_SERVER_TOOL)) write_server_part(r, p);
                break;
            default:
                break;
        }
    }
}

void write_system(GemReq* r, const RequestOpts* o) {
    const char* parts[3] = {
        str_or(o->system_cached, ""),
        str_or(o->system_rest, ""),
        str_or(o->system_dynamic, ""),
    };
    if (!parts[0][0] && !parts[1][0] && !parts[2][0]) return;
    r->tmp.count = 0;
    for (const char* p : parts) {
        if (!p[0]) continue;
        if (r->tmp.count) buf_append(&r->tmp, "\n\n", 2);
        buf_append(&r->tmp, p, (u32)strlen(p));
    }
    JsonWriter* w = &r->w;
    jw_key(w, "systemInstruction");
    jw_obj_begin(w);
    jw_key(w, "parts");
    jw_arr_begin(w);
    jw_obj_begin(w);
    jw_key(w, "text");
    jw_str_n(w, r->tmp.data, r->tmp.count);
    jw_obj_end(w);
    jw_arr_end(w);
    jw_obj_end(w);
}

// Google Search next to function declarations needs Gemini 3+ "tool context circulation"; 2.5 can't combine them.
void write_tools(GemReq* r, const RequestOpts* o, const ModelCaps* caps) {
    const bool search = (o->flags & REQ_WEB_SEARCH) && (caps->effort_kind != EK_GEMINI_BUDGET || !o->tool_count);
    if (!o->tool_count && !search) return;
    JsonWriter* w = &r->w;
    jw_key(w, "tools");
    jw_arr_begin(w);
    if (o->tool_count) {
        jw_obj_begin(w);
        jw_key(w, "functionDeclarations");
        jw_arr_begin(w);
        for (u32 i = 0; i < o->tool_count; ++i) {
            const ToolSpec* s = &o->tools[i];
            if (!s->name || !s->name[0]) continue;
            jw_obj_begin(w);
            kv(w, "name", s->name);
            if (s->description && s->description[0]) kv(w, "description", s->description);
            jw_key(w, "parametersJsonSchema");      // full JSON Schema: no OpenAPI-subset conversion needed
            raw_or(r, s->schema_json, JSON_OBJECT, "{\"type\":\"object\",\"properties\":{}}");
            jw_obj_end(w);
        }
        jw_arr_end(w);
        jw_obj_end(w);
    }
    if (search) {
        jw_obj_begin(w);
        jw_key(w, "googleSearch");
        jw_obj_begin(w);
        jw_obj_end(w);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    if (search && o->tool_count) {
        jw_key(w, "toolConfig");
        jw_obj_begin(w);
        jw_key(w, "includeServerSideToolInvocations");
        jw_bool(w, true);
        jw_obj_end(w);
    }
}

// Gemini 2.5 thinking budgets per effort, from the OpenAI-compatibility mapping table in the Gemini docs.
u32 budget_for(u8 e) {
    switch (e) {
        case EFF_NONE: return 0;
        case EFF_MINIMAL:
        case EFF_LOW: return 1024;
        case EFF_MEDIUM: return 8192;
        default: return 24576;
    }
}

void write_generation_config(GemReq* r, const RequestOpts* o, const ModelCaps* caps) {
    JsonWriter* w = &r->w;
    jw_key(w, "generationConfig");
    jw_obj_begin(w);
    const u32 max_out = o->max_output ? o->max_output : caps->default_output;
    if (max_out) {
        jw_key(w, "maxOutputTokens");
        jw_u64(w, max_out);
    }
    if (caps->effort_kind == EK_GEMINI_LEVEL || caps->effort_kind == EK_GEMINI_BUDGET) {
        const u8 e = model_effort(caps, o->effort);
        jw_key(w, "thinkingConfig");
        jw_obj_begin(w);
        jw_key(w, "includeThoughts");
        jw_bool(w, !(caps->effort_kind == EK_GEMINI_BUDGET && e == EFF_NONE));
        if (e != EFF_DEFAULT) {
            if (caps->effort_kind == EK_GEMINI_LEVEL) {
                kv(w, "thinkingLevel", effort_id(e));
            } else {
                jw_key(w, "thinkingBudget");
                jw_u64(w, budget_for(e));
            }
        }
        jw_obj_end(w);
    }
    jw_obj_end(w);
}

// Model ids go into the URL path: [A-Za-z0-9._-] only ("models/" prefix tolerated).
bool model_path_id(const char* model, const char** out) {
    if (!strncmp(model, "models/", 7)) model += 7;
    if (!model[0] || strlen(model) > 128) return false;
    for (const char* p = model; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_'))
            return false;
    }
    *out = model;
    return true;
}

}  // namespace

bool gem_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body) {
    const char* model = nullptr;
    if (!o || !o->model || !model_path_id(o->model, &model)) {
        snprintf(path, path_cap, "invalid Gemini model id");
        return false;
    }
    snprintf(path, path_cap, "/models/%s:streamGenerateContent?alt=sse", model);   // base has the version
    ModelCaps scratch;
    const ModelCaps* caps = model_caps(PROV_GOOGLE, model, &scratch);

    GemReq r = {};
    r.t = t;
    r.role = NO_ROLE;
    JsonWriter* w = &r.w;
    jw_init(w, body);
    jw_obj_begin(w);
    write_system(&r, o);
    jw_key(w, "contents");
    jw_arr_begin(w);
    for (u32 m = 0; t && m < t->msgs.count; ++m) {
        if (t->msgs.data[m].role == ROLE_USER) write_user(&r, m);
        else write_model(&r, m);
    }
    contents_end(&r);
    jw_arr_end(w);
    write_tools(&r, o, caps);
    write_generation_config(&r, o, caps);
    jw_obj_end(w);
    json_free(&r.doc);
    vec_free(&r.tmp);
    return true;
}
