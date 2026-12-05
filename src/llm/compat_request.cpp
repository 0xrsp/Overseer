// OpenAI-compatible chat completions request writer: POST /v1/chat/completions, streaming with usage.
#include "zc/json.h"
#include "llm/provider.h"
#include <stdio.h>
#include <string.h>

void anthropic_json_copy(JsonWriter* w, const JsonDoc* d, u32 n);     // re-serializes a parsed node (anthropic_request.cpp)

namespace {

bool is_json_object(JsonDoc* d, const char* s) {
    return s && s[0] && json_parse(d, s, (u32)strlen(s)) && json_kind(d, 0) == JSON_OBJECT;
}

bool sendable(const Part* p) { return !(p->flags & PF_SERVER_TOOL) && p->kind != PART_NOTICE; }

void write_system(JsonWriter* w, const RequestOpts* o) {
    const char* parts[3] = {
        o->system_cached && o->system_cached[0] ? o->system_cached : nullptr,
        o->system_rest && o->system_rest[0] ? o->system_rest : nullptr,
        o->system_dynamic && o->system_dynamic[0] ? o->system_dynamic : nullptr,
    };
    if (!parts[0] && !parts[1] && !parts[2]) return;
    Vec<char> s = {};
    for (const char* p : parts) {
        if (!p) continue;
        if (s.count) buf_append(&s, "\n\n", 2);
        buf_append(&s, p, (u32)strlen(p));
    }
    jw_obj_begin(w);
    jw_key(w, "role");
    jw_str(w, "system");
    jw_key(w, "content");
    jw_str_n(w, s.data, s.count);
    jw_obj_end(w);
    vec_free(&s);
}

// Tool results become "tool" messages (they must follow the assistant's tool_calls), then text + images as one
// user message.
void write_user(JsonWriter* w, const Transcript* t, u32 m) {
    const Msg* msg = &t->msgs.data[m];
    bool has_image = false, has_text = false;
    for (u32 i = 0; i < msg->part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        if (!sendable(p)) continue;
        if (p->kind == PART_TOOL_RESULT) {
            jw_obj_begin(w);
            jw_key(w, "role");
            jw_str(w, "tool");
            jw_key(w, "tool_call_id");
            jw_str(w, tr_s(t, p->id));
            jw_key(w, "content");
            jw_str(w, tr_s(t, p->text));
            jw_obj_end(w);
        }
        has_image |= p->kind == PART_IMAGE && p->data;
        has_text |= p->kind == PART_TEXT && p->text;
    }
    if (!has_text && !has_image) return;
    jw_obj_begin(w);
    jw_key(w, "role");
    jw_str(w, "user");
    jw_key(w, "content");
    if (!has_image) {           // plain string: understood by every server
        Vec<char> s = {};
        for (u32 i = 0; i < msg->part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            if (p->kind != PART_TEXT || !p->text) continue;
            if (s.count) buf_append(&s, "\n\n", 2);
            buf_append(&s, tr_s(t, p->text), (u32)strlen(tr_s(t, p->text)));
        }
        jw_str_n(w, s.data, s.count);
        vec_free(&s);
    } else {
        jw_arr_begin(w);
        for (u32 i = 0; i < msg->part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            if (p->kind == PART_TEXT && p->text) {
                jw_obj_begin(w);
                jw_key(w, "type");
                jw_str(w, "text");
                jw_key(w, "text");
                jw_str(w, tr_s(t, p->text));
                jw_obj_end(w);
            } else if (p->kind == PART_IMAGE && p->data) {
                Vec<char> url = {};
                buf_printf(&url, "data:%s;base64,", p->text ? tr_s(t, p->text) : "image/png");
                buf_append(&url, tr_s(t, p->data), (u32)strlen(tr_s(t, p->data)));
                jw_obj_begin(w);
                jw_key(w, "type");
                jw_str(w, "image_url");
                jw_key(w, "image_url");
                jw_obj_begin(w);
                jw_key(w, "url");
                jw_str_n(w, url.data, url.count);
                jw_obj_end(w);
                jw_obj_end(w);
                vec_free(&url);
            }
        }
        jw_arr_end(w);
    }
    jw_obj_end(w);
}

void write_assistant(JsonWriter* w, const Transcript* t, u32 m) {
    const Msg* msg = &t->msgs.data[m];
    Vec<char> text = {};
    u32 calls = 0;
    for (u32 i = 0; i < msg->part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        if (!sendable(p)) continue;
        if (p->kind == PART_TEXT && p->text) {
            if (text.count) buf_append(&text, "\n\n", 2);
            buf_append(&text, tr_s(t, p->text), (u32)strlen(tr_s(t, p->text)));
        }
        calls += p->kind == PART_TOOL_CALL;
    }
    if (!text.count && !calls) return;
    jw_obj_begin(w);
    jw_key(w, "role");
    jw_str(w, "assistant");
    jw_key(w, "content");
    if (text.count) jw_str_n(w, text.data, text.count);
    else jw_null(w);
    vec_free(&text);
    if (calls) {
        jw_key(w, "tool_calls");
        jw_arr_begin(w);
        for (u32 i = 0; i < msg->part_count; ++i) {
            const Part* p = tr_part(t, m, i);
            if (!sendable(p) || p->kind != PART_TOOL_CALL) continue;
            jw_obj_begin(w);
            jw_key(w, "id");
            jw_str(w, tr_s(t, p->id));
            jw_key(w, "type");
            jw_str(w, "function");
            jw_key(w, "function");
            jw_obj_begin(w);
            jw_key(w, "name");
            jw_str(w, tr_s(t, p->name));
            jw_key(w, "arguments");
            jw_str(w, p->args ? tr_s(t, p->args) : "{}");
            jw_obj_end(w);
            jw_obj_end(w);
        }
        jw_arr_end(w);
    }
    jw_obj_end(w);
}

void write_tools(JsonWriter* w, const RequestOpts* o, JsonDoc* scratch) {
    if (!o->tool_count) return;
    jw_key(w, "tools");
    jw_arr_begin(w);
    for (u32 i = 0; i < o->tool_count; ++i) {
        const ToolSpec* s = &o->tools[i];
        jw_obj_begin(w);
        jw_key(w, "type");
        jw_str(w, "function");
        jw_key(w, "function");
        jw_obj_begin(w);
        jw_key(w, "name");
        jw_str(w, s->name);
        if (s->description && s->description[0]) {
            jw_key(w, "description");
            jw_str(w, s->description);
        }
        jw_key(w, "parameters");
        if (is_json_object(scratch, s->schema_json)) anthropic_json_copy(w, scratch, 0);
        else jw_raw(w, "{\"type\":\"object\"}", 17);
        jw_obj_end(w);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

}  // namespace

bool compat_build_request(const Transcript* t, const RequestOpts* o, char* path, u32 path_cap, Vec<char>* body) {
    if (!o->model || !o->model[0]) {
        snprintf(path, path_cap, "no model");
        return false;
    }
    snprintf(path, path_cap, "/v1/chat/completions");
    JsonDoc scratch = {};
    JsonWriter w;
    jw_init(&w, body);
    jw_obj_begin(&w);
    jw_key(&w, "model");
    jw_str(&w, o->model);
    jw_key(&w, "stream");
    jw_bool(&w, true);
    jw_key(&w, "stream_options");
    jw_obj_begin(&w);
    jw_key(&w, "include_usage");
    jw_bool(&w, true);
    jw_obj_end(&w);
    if (o->max_output) {        // otherwise the server's own default (local models: their context setting)
        jw_key(&w, "max_tokens");
        jw_u64(&w, o->max_output);
    }
    if (o->effort != EFF_DEFAULT) {
        jw_key(&w, "reasoning_effort");
        jw_str(&w, effort_id(o->effort));
    }
    write_tools(&w, o, &scratch);
    jw_key(&w, "messages");
    jw_arr_begin(&w);
    write_system(&w, o);
    for (u32 m = 0; m < t->msgs.count; ++m) {
        if (t->msgs.data[m].role == ROLE_USER) write_user(&w, t, m);
        else write_assistant(&w, t, m);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    json_free(&scratch);
    return true;
}
