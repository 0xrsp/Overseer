// JSON-RPC helpers: ids, newline framing, JSON re-serialization (see jsonrpc.h).
#include "mcp/jsonrpc.h"
#include <string.h>

void jrpc_write_id(JsonWriter* w, const JrpcId* id) {
    if (!id || !id->valid) jw_null(w);
    else if (id->is_string) jw_str(w, id->text);
    else jw_raw(w, id->text, (u32)strlen(id->text));
}

bool jrpc_id_from(const JsonDoc* d, u32 node, JrpcId* out) {
    *out = {};
    const JsonNode* n = json_node(d, node);
    if (!n || (n->kind != JSON_NUMBER && n->kind != JSON_STRING)) return false;
    if (n->len >= sizeof(out->text)) return false;
    memcpy(out->text, d->strs.data + n->str, n->len);
    out->text[n->len] = 0;
    if (n->kind == JSON_STRING && memchr(out->text, 0, n->len)) return false;    // embedded NUL
    out->is_string = n->kind == JSON_STRING;
    out->valid = true;
    return true;
}

void jrpc_lines_feed(JrpcLines* l, const char* bytes, u32 len, JrpcLineFn fn, void* user, u32 max) {
    if (!max) max = JRPC_MAX_MESSAGE;
    u32 i = 0;
    while (i < len) {
        const char* nl = (const char*)memchr(bytes + i, '\n', len - i);
        const u32 end = nl ? (u32)(nl - bytes) : len;
        const u32 n = end - i;
        if (!l->overflow) {
            if (l->line.count + n > max) {
                l->overflow = true;
                l->line.count = 0;
            } else if (n && !vec_append(&l->line, bytes + i, n)) {
                l->overflow = true;     // out of memory: drop the line
                l->line.count = 0;
            }
        }
        if (!nl) break;
        if (l->overflow) {
            ++l->dropped;
            l->overflow = false;
        } else {
            u32 ll = l->line.count;
            if (ll && l->line.data[ll - 1] == '\r') --ll;
            u32 s = 0;
            while (s < ll && (l->line.data[s] == ' ' || l->line.data[s] == '\t')) ++s;
            if (s < ll) fn(user, l->line.data + s, ll - s);
        }
        l->line.count = 0;
        i = end + 1;
    }
}

void jrpc_lines_free(JrpcLines* l) {
    vec_free(&l->line);
    *l = {};
}

// The writer tracks commas for JSON_MAX_DEPTH nesting levels: anything deeper is written as null.
void jrpc_write_value(JsonWriter* w, const JsonDoc* d, u32 node) {
    const JsonNode* n = json_node(d, node);
    if (!n || ((n->kind == JSON_ARRAY || n->kind == JSON_OBJECT) && w->depth + 1 >= ARRAY_COUNT(w->need_comma))) {
        jw_null(w);
        return;
    }
    switch (n->kind) {
        case JSON_NULL: jw_null(w); break;
        case JSON_FALSE: jw_bool(w, false); break;
        case JSON_TRUE: jw_bool(w, true); break;
        case JSON_NUMBER: jw_raw(w, d->strs.data + n->str, n->len); break;
        case JSON_STRING: jw_str_n(w, d->strs.data + n->str, n->len); break;
        case JSON_ARRAY:
            jw_arr_begin(w);
            for (u32 c = n->first; c != JSON_NONE; c = d->nodes.data[c].next) jrpc_write_value(w, d, c);
            jw_arr_end(w);
            break;
        case JSON_OBJECT:
            jw_obj_begin(w);
            for (u32 c = n->first; c != JSON_NONE; c = d->nodes.data[c].next) {
                jw_key(w, json_key(d, c));
                jrpc_write_value(w, d, c);
            }
            jw_obj_end(w);
            break;
        default: jw_null(w); break;
    }
}

bool jrpc_write_json(JsonWriter* w, const char* json, u32 len, u8 want_kind) {
    JsonDoc d = {};
    const bool ok = json && json_parse(&d, json, len) && (want_kind == 0xFF || json_kind(&d, 0) == want_kind);
    if (ok) jrpc_write_value(w, &d, 0);
    json_free(&d);
    return ok;
}
