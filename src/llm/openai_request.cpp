// OpenAI Responses API request (read 2026-12-04): the neutral transcript → `input` items, stateless (store:false)
// with encrypted reasoning replayed. The system prompt goes into one developer message at the start of `input`, not
// top-level `instructions`: from GPT-6.2 on, `instructions` are appended after `input` and never cached.
// ChatGPT plan variant (Sign in with ChatGPT, siwc "preview limitations"): no max_output_tokens, function tools
// grouped in one namespace (replayed calls carry it).
#include "zc/json.h"
#include "llm/models.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

bool oai_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
bool oai_build_request_chatgpt(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body);
extern const char* const g_oai_tool_namespace;

namespace {

struct OaiReq {
    JsonWriter w;
    const Transcript* t;
    bool chatgpt;           // ChatGPT plan variant
    JsonDoc doc;            // scratch for validating raw JSON (schemas, tool args)
    Vec<char> tmp;          // scratch for concatenated strings (data URLs, system text)
};

const char* str_or(const char* s, const char* fallback) { return s && s[0] ? s : fallback; }

// Writes `json` raw when it parses as a JSON value of kind `kind`, else `fallback`.
void raw_or(OaiReq* r, const char* json, u8 kind, const char* fallback) {
    const u32 n = json ? (u32)strlen(json) : 0;
    if (n && json_parse(&r->doc, json, n) && json_kind(&r->doc, 0) == kind) jw_raw(&r->w, json, n);
    else jw_raw(&r->w, fallback, (u32)strlen(fallback));
}

// Writes `json` as a whole array element when it is a JSON object; nothing otherwise.
void raw_object(OaiReq* r, const char* json) {
    const u32 n = (u32)strlen(json);
    if (n && json_parse(&r->doc, json, n) && json_kind(&r->doc, 0) == JSON_OBJECT) jw_raw(&r->w, json, n);
}

// Writes a+b+c+d as one JSON string.
void str_cat(OaiReq* r, const char* a, const char* b, const char* c, const char* d = "") {
    r->tmp.count = 0;
    buf_append(&r->tmp, a, (u32)strlen(a));
    buf_append(&r->tmp, b, (u32)strlen(b));
    buf_append(&r->tmp, c, (u32)strlen(c));
    buf_append(&r->tmp, d, (u32)strlen(d));
    jw_str_n(&r->w, r->tmp.data, r->tmp.count);
}

void data_url(OaiReq* r, const char* media_type, const char* base64) { str_cat(r, "data:", media_type, ";base64,", base64); }

void kv(JsonWriter* w, const char* k, const char* v) {
    jw_key(w, k);
    jw_str(w, v);
}

// Tool call ids from other providers may hold characters the API rejects: [A-Za-z0-9_-], at most 64 bytes. The
// same mapping is applied to the call and to its result, so they keep matching.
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

void write_system(OaiReq* r, const RequestOpts* o) {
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
    jw_obj_begin(w);
    kv(w, "type", "message");
    kv(w, "role", "developer");
    jw_key(w, "content");
    jw_arr_begin(w);
    jw_obj_begin(w);
    kv(w, "type", "input_text");
    jw_key(w, "text");
    jw_str_n(w, r->tmp.data, r->tmp.count);
    jw_obj_end(w);
    jw_arr_end(w);
    jw_obj_end(w);
}

void write_user_content(OaiReq* r, const Part* p) {
    JsonWriter* w = &r->w;
    const Transcript* t = r->t;
    jw_obj_begin(w);
    if (p->kind == PART_TEXT) {
        kv(w, "type", "input_text");
        kv(w, "text", tr_s(t, p->text));
    } else if (p->kind == PART_IMAGE) {
        kv(w, "type", "input_image");
        jw_key(w, "image_url");
        data_url(r, str_or(tr_s(t, p->text), "image/png"), tr_s(t, p->data));
    } else {
        kv(w, "type", "input_file");
        kv(w, "filename", str_or(tr_s(t, p->name), "document.pdf"));
        jw_key(w, "file_data");
        data_url(r, str_or(tr_s(t, p->text), "application/pdf"), tr_s(t, p->data));
    }
    jw_obj_end(w);
}

void write_user(OaiReq* r, u32 m) {
    JsonWriter* w = &r->w;
    const Transcript* t = r->t;
    bool open = false;
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        if (p->kind == PART_TEXT || p->kind == PART_IMAGE || p->kind == PART_DOCUMENT) {
            if (p->kind == PART_TEXT && !tr_s(t, p->text)[0]) continue;
            if (p->kind != PART_TEXT && !tr_s(t, p->data)[0]) continue;
            if (!open) {
                jw_obj_begin(w);
                kv(w, "type", "message");
                kv(w, "role", "user");
                jw_key(w, "content");
                jw_arr_begin(w);
                open = true;
            }
            write_user_content(r, p);
        } else if (p->kind == PART_TOOL_RESULT && !(p->flags & PF_SERVER_TOOL)) {
            if (open) {
                jw_arr_end(w);
                jw_obj_end(w);
                open = false;
            }
            jw_obj_begin(w);
            kv(w, "type", "function_call_output");
            kv_id(w, "call_id", tr_s(t, p->id));
            kv(w, "output", tr_s(t, p->text));
            jw_obj_end(w);
        }
    }
    if (open) {
        jw_arr_end(w);
        jw_obj_end(w);
    }
}

bool is_phase(const char* s) { return !strcmp(s, "commentary") || !strcmp(s, "final_answer"); }

void write_assistant(OaiReq* r, u32 m) {
    JsonWriter* w = &r->w;
    const Transcript* t = r->t;
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        const bool own = p->provider == PROV_OPENAI;
        switch (p->kind) {
            case PART_TEXT:
                if (!tr_s(t, p->text)[0]) break;
                jw_obj_begin(w);
                kv(w, "type", "message");
                kv(w, "role", "assistant");
                jw_key(w, "content");
                jw_arr_begin(w);
                jw_obj_begin(w);
                kv(w, "type", "output_text");
                kv(w, "text", tr_s(t, p->text));
                jw_obj_end(w);
                jw_arr_end(w);
                if (own && is_phase(tr_s(t, p->opaque))) kv(w, "phase", tr_s(t, p->opaque));
                jw_obj_end(w);
                break;
            case PART_THINKING:     // our own reasoning items only; they are useless without encrypted content
                if (!own || !tr_s(t, p->opaque)[0]) break;
                jw_obj_begin(w);
                kv(w, "type", "reasoning");
                if (tr_s(t, p->id)[0]) kv(w, "id", tr_s(t, p->id));
                jw_key(w, "summary");
                jw_arr_begin(w);
                if (tr_s(t, p->text)[0]) {
                    jw_obj_begin(w);
                    kv(w, "type", "summary_text");
                    kv(w, "text", tr_s(t, p->text));
                    jw_obj_end(w);
                }
                jw_arr_end(w);
                kv(w, "encrypted_content", tr_s(t, p->opaque));
                jw_obj_end(w);
                break;
            case PART_TOOL_CALL:
                if (p->flags & PF_SERVER_TOOL) {    // our own web_search_call items, verbatim (opaque = item JSON)
                    if (own) raw_object(r, tr_s(t, p->opaque));
                    break;
                }
                jw_obj_begin(w);
                kv(w, "type", "function_call");
                kv_id(w, "call_id", tr_s(t, p->id));
                kv(w, "name", tr_s(t, p->name));
                if (r->chatgpt) kv(w, "namespace", g_oai_tool_namespace);
                kv(w, "arguments", str_or(tr_s(t, p->args), "{}"));
                jw_obj_end(w);
                break;
            default:                // images, server tool results, notices: not replayed
                break;
        }
    }
}

void write_tools(OaiReq* r, const RequestOpts* o) {
    const bool search = (o->flags & REQ_WEB_SEARCH) != 0;
    if (!o->tool_count && !search) return;
    JsonWriter* w = &r->w;
    jw_key(w, "tools");
    jw_arr_begin(w);
    const bool ns = r->chatgpt && o->tool_count;
    if (ns) {
        jw_obj_begin(w);
        kv(w, "type", "namespace");
        kv(w, "name", g_oai_tool_namespace);
        kv(w, "description", "Tools of the desktop app you run in: files, shell, browser, MCP servers, skills.");
        jw_key(w, "tools");
        jw_arr_begin(w);
    }
    for (u32 i = 0; i < o->tool_count; ++i) {
        const ToolSpec* s = &o->tools[i];
        if (!s->name || !s->name[0]) continue;
        jw_obj_begin(w);
        kv(w, "type", "function");
        kv(w, "name", s->name);
        if (s->description && s->description[0]) kv(w, "description", s->description);
        jw_key(w, "parameters");
        raw_or(r, s->schema_json, JSON_OBJECT, "{\"type\":\"object\",\"properties\":{}}");
        jw_key(w, "strict");
        jw_bool(w, false);
        jw_obj_end(w);
    }
    if (ns) {
        jw_arr_end(w);
        jw_obj_end(w);
    }
    if (search) {
        jw_obj_begin(w);
        kv(w, "type", "web_search");
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

bool build(const Transcript* t, const RequestOpts* o, bool chatgpt, char* path, u32 path_cap, Vec<char>* body) {
    if (!o || !o->model || !o->model[0]) {
        snprintf(path, path_cap, "no model selected");
        return false;
    }
    snprintf(path, path_cap, "/v1/responses");
    ModelCaps scratch;
    const ModelCaps* caps = model_caps(PROV_OPENAI, o->model, &scratch);
    const bool reasoning = caps->effort_kind == EK_OPENAI;

    OaiReq r = {};
    r.t = t;
    r.chatgpt = chatgpt;
    JsonWriter* w = &r.w;
    jw_init(w, body);
    jw_obj_begin(w);
    kv(w, "model", o->model);
    jw_key(w, "stream");
    jw_bool(w, true);
    jw_key(w, "store");
    jw_bool(w, false);
    if (reasoning) {
        jw_key(w, "include");
        jw_arr_begin(w);
        jw_str(w, "reasoning.encrypted_content");
        jw_arr_end(w);
        jw_key(w, "reasoning");
        jw_obj_begin(w);
        const u8 e = model_effort(caps, o->effort);
        if (e != EFF_DEFAULT) kv(w, "effort", effort_id(e));
        kv(w, "summary", "auto");
        jw_obj_end(w);
    }
    u32 max_out = o->max_output ? o->max_output : caps->default_output;
    if (max_out && max_out < 16) max_out = 16;      // API minimum
    if (max_out && !chatgpt) {
        jw_key(w, "max_output_tokens");
        jw_u64(w, max_out);
    }
    if (o->cache_key && o->cache_key[0] && !(o->flags & REQ_NO_CACHE)) kv(w, "prompt_cache_key", o->cache_key);
    write_tools(&r, o);

    jw_key(w, "input");
    jw_arr_begin(w);
    write_system(&r, o);
    for (u32 m = 0; t && m < t->msgs.count; ++m) {
        if (t->msgs.data[m].role == ROLE_USER) write_user(&r, m);
        else write_assistant(&r, m);
    }
    jw_arr_end(w);
    jw_obj_end(w);
    json_free(&r.doc);
    vec_free(&r.tmp);
    return true;
}

}  // namespace

extern const char* const g_oai_tool_namespace = "ade";

bool oai_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body) {
    return build(t, o, false, path, path_cap, body);
}

bool oai_build_request_chatgpt(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body) {
    return build(t, o, true, path, path_cap, body);
}
