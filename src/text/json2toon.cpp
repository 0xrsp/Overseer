// JSON -> TOON encoder and savings gate (json2toon.h). Pure (no Win32).
#include "text/json2toon.h"
#include "zc/json.h"
#include <string.h>

namespace {

constexpr u32 TOON_MAX_DEPTH = 64;

struct Writer {
    Vec<char>* out;
    bool failed;
};

void put_bytes(Writer* w, const char* s, u32 len) {
    if (w->failed || !len) return;
    if (len >= 0xFFFFFFFFu - w->out->count || !vec_reserve(w->out, w->out->count + len + 1)) {
        w->failed = true;
        return;
    }
    memcpy(w->out->data + w->out->count, s, len);
    w->out->count += len;
    w->out->data[w->out->count] = 0;
}

void put_char(Writer* w, char c) {
    put_bytes(w, &c, 1);
}

void put_u32(Writer* w, u32 v) {
    char tmp[16];
    u32 n = sizeof(tmp);
    do {
        tmp[--n] = (char)('0' + (v % 10));
        v /= 10;
    } while (v);
    put_bytes(w, tmp + n, (u32)sizeof(tmp) - n);
}

void put_indent(Writer* w, u32 level) {
    static const char SPACES[] = "                ";  // 16 spaces
    u32 n = level * 2;
    while (n > 0 && !w->failed) {
        const u32 chunk = n < 16 ? n : 16;
        put_bytes(w, SPACES, chunk);
        n -= chunk;
    }
}

void put_quoted(Writer* w, const char* s, u32 len) {
    put_char(w, '"');
    if (len && !w->failed) {
        const u32 before = w->out->count;
        json_escape(w->out, s, len);
        if (w->out->count - before < len) w->failed = true;
    }
    put_char(w, '"');
}

bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool is_primitive(u8 kind) {
    return kind == JSON_NULL || kind == JSON_FALSE || kind == JSON_TRUE || kind == JSON_NUMBER || kind == JSON_STRING;
}

// True when `s` matches a JSON number or leading-zero numeric literal (e.g., "0", "123", "05", "3.14", "1e-5").
// Callers already check leading '-', so this handles non-negative numeric forms too.
bool is_numeric_literal(const char* s, u32 len) {
    if (!len) return false;
    u32 i = 0;
    if (s[i] == '-') {
        ++i;
        if (i >= len) return false;
    }
    if (s[i] < '0' || s[i] > '9') return false;
    while (i < len && s[i] >= '0' && s[i] <= '9') ++i;
    if (i < len && s[i] == '.') {
        ++i;
        const u32 start = i;
        while (i < len && s[i] >= '0' && s[i] <= '9') ++i;
        if (i == start) return false;
    }
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < len && (s[i] == '+' || s[i] == '-')) ++i;
        const u32 start = i;
        while (i < len && s[i] >= '0' && s[i] <= '9') ++i;
        if (i == start) return false;
    }
    return i == len;
}

bool needs_quote_string(const char* s, u32 len) {
    if (!len) return true;
    if (is_ascii_ws(s[0]) || is_ascii_ws(s[len - 1])) return true;
    if (s[0] == '-') return true;
    if ((len == 4 && !memcmp(s, "true", 4)) || (len == 5 && !memcmp(s, "false", 5)) || (len == 4 && !memcmp(s, "null", 4)))
        return true;
    if (is_numeric_literal(s, len)) return true;
    for (u32 i = 0; i < len; ++i) {
        const u8 c = (u8)s[i];
        if (c < 0x20) return true;
        if (c == ',' || c == ':' || c == '"' || c == '\\' || c == '[' || c == ']' || c == '{' || c == '}')
            return true;
    }
    return false;
}

// TOON unquoted key rule: /^[A-Za-z_][A-Za-z0-9_.]*$/
bool needs_quote_key(const char* s, u32 len) {
    if (!len) return true;
    const u8 c0 = (u8)s[0];
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) return true;
    for (u32 i = 1; i < len; ++i) {
        const u8 c = (u8)s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.'))
            return true;
    }
    return false;
}

void put_key(Writer* w, const JsonDoc* d, const JsonNode* n) {
    const char* s = n->key == JSON_NONE ? "" : d->strs.data + n->key;
    const u32 len = n->klen;
    if (needs_quote_key(s, len)) put_quoted(w, s, len);
    else put_bytes(w, s, len);
}

void put_primitive(Writer* w, const JsonDoc* d, const JsonNode* n) {
    switch (n->kind) {
    case JSON_NULL: put_bytes(w, "null", 4); break;
    case JSON_FALSE: put_bytes(w, "false", 5); break;
    case JSON_TRUE: put_bytes(w, "true", 4); break;
    case JSON_NUMBER: put_bytes(w, d->strs.data + n->str, n->len); break;
    case JSON_STRING: {
        const char* s = d->strs.data + n->str;
        if (needs_quote_string(s, n->len)) put_quoted(w, s, n->len);
        else put_bytes(w, s, n->len);
        break;
    }
    default: w->failed = true; break;
    }
}

bool is_primitive_array(const JsonDoc* d, const JsonNode* arr) {
    if (arr->kind != JSON_ARRAY || arr->count == 0) return false;
    for (u32 ch = arr->first; ch != JSON_NONE; ch = d->nodes.data[ch].next)
        if (!is_primitive(d->nodes.data[ch].kind)) return false;
    return true;
}

// Uniform array of >= 2 non-empty objects with identical ordered key sets and all primitive values.
bool is_tabular_array(const JsonDoc* d, const JsonNode* arr) {
    if (arr->kind != JSON_ARRAY || arr->count < 2) return false;
    const JsonNode* first = json_node(d, arr->first);
    if (!first || first->kind != JSON_OBJECT || first->count == 0) return false;
    for (u32 f = first->first; f != JSON_NONE; f = d->nodes.data[f].next)
        if (!is_primitive(d->nodes.data[f].kind)) return false;
    for (u32 el = first->next; el != JSON_NONE; el = d->nodes.data[el].next) {
        const JsonNode* obj = &d->nodes.data[el];
        if (obj->kind != JSON_OBJECT || obj->count != first->count) return false;
        u32 f1 = first->first;
        u32 f2 = obj->first;
        while (f1 != JSON_NONE && f2 != JSON_NONE) {
            const JsonNode* n1 = &d->nodes.data[f1];
            const JsonNode* n2 = &d->nodes.data[f2];
            if (!is_primitive(n2->kind)) return false;
            if (n1->klen != n2->klen) return false;
            if (n1->klen && memcmp(d->strs.data + n1->key, d->strs.data + n2->key, n1->klen) != 0) return false;
            f1 = n1->next;
            f2 = n2->next;
        }
        if (f1 != JSON_NONE || f2 != JSON_NONE) return false;
    }
    return true;
}

void put_tabular_header_and_rows(Writer* w, const JsonDoc* d, const JsonNode* arr, u32 row_indent) {
    const JsonNode* first = &d->nodes.data[arr->first];
    put_char(w, '[');
    put_u32(w, arr->count);
    put_bytes(w, "]{", 2);
    bool comma = false;
    for (u32 f = first->first; f != JSON_NONE; f = d->nodes.data[f].next) {
        if (comma) put_char(w, ',');
        put_key(w, d, &d->nodes.data[f]);
        comma = true;
    }
    put_bytes(w, "}:", 2);
    for (u32 el = arr->first; el != JSON_NONE && !w->failed; el = d->nodes.data[el].next) {
        put_char(w, '\n');
        put_indent(w, row_indent);
        bool rcomma = false;
        for (u32 f = d->nodes.data[el].first; f != JSON_NONE; f = d->nodes.data[f].next) {
            if (rcomma) put_char(w, ',');
            put_primitive(w, d, &d->nodes.data[f]);
            rcomma = true;
        }
    }
}

void put_primitive_array(Writer* w, const JsonDoc* d, const JsonNode* arr) {
    put_char(w, '[');
    put_u32(w, arr->count);
    put_bytes(w, "]: ", 3);
    bool comma = false;
    for (u32 ch = arr->first; ch != JSON_NONE && !w->failed; ch = d->nodes.data[ch].next) {
        if (comma) put_char(w, ',');
        put_primitive(w, d, &d->nodes.data[ch]);
        comma = true;
    }
}

void emit_object_fields(Writer* w, const JsonDoc* d, u32 obj_idx, u32 indent, u32 depth);
void emit_list_item(Writer* w, const JsonDoc* d, u32 elem_idx, u32 indent, u32 depth);

void emit_field(Writer* w, const JsonDoc* d, u32 field_idx, u32 field_indent, u32 child_indent, bool on_dash, u32 depth) {
    if (w->failed) return;
    if (depth > TOON_MAX_DEPTH) { w->failed = true; return; }
    const JsonNode* n = &d->nodes.data[field_idx];
    put_indent(w, field_indent);
    if (on_dash) put_bytes(w, "- ", 2);
    put_key(w, d, n);
    if (is_primitive(n->kind)) {
        put_bytes(w, ": ", 2);
        put_primitive(w, d, n);
    } else if (n->kind == JSON_OBJECT) {
        if (n->count == 0) {
            put_bytes(w, ": {}", 4);
        } else {
            put_char(w, ':');
            put_char(w, '\n');
            emit_object_fields(w, d, field_idx, child_indent, depth + 1);
        }
    } else if (n->kind == JSON_ARRAY) {
        if (n->count == 0) {
            put_bytes(w, "[0]:", 4);
        } else if (is_tabular_array(d, n)) {
            put_tabular_header_and_rows(w, d, n, child_indent);
        } else if (is_primitive_array(d, n)) {
            put_primitive_array(w, d, n);
        } else {
            put_char(w, '[');
            put_u32(w, n->count);
            put_bytes(w, "]:", 2);
            for (u32 el = n->first; el != JSON_NONE && !w->failed; el = d->nodes.data[el].next) {
                put_char(w, '\n');
                emit_list_item(w, d, el, child_indent, depth + 1);
            }
        }
    }
}

void emit_object_fields(Writer* w, const JsonDoc* d, u32 obj_idx, u32 indent, u32 depth) {
    if (w->failed) return;
    if (depth > TOON_MAX_DEPTH) { w->failed = true; return; }
    bool first = true;
    for (u32 ch = d->nodes.data[obj_idx].first; ch != JSON_NONE && !w->failed; ch = d->nodes.data[ch].next) {
        if (!first) put_char(w, '\n');
        emit_field(w, d, ch, indent, indent + 1, false, depth);
        first = false;
    }
}

void emit_list_item(Writer* w, const JsonDoc* d, u32 elem_idx, u32 indent, u32 depth) {
    if (w->failed) return;
    if (depth > TOON_MAX_DEPTH) { w->failed = true; return; }
    const JsonNode* n = &d->nodes.data[elem_idx];
    if (is_primitive(n->kind)) {
        put_indent(w, indent);
        put_bytes(w, "- ", 2);
        put_primitive(w, d, n);
    } else if (n->kind == JSON_OBJECT) {
        if (n->count == 0) {
            put_indent(w, indent);
            put_bytes(w, "- {}", 4);
        } else {
            const u32 f1 = n->first;
            emit_field(w, d, f1, indent, indent + 2, true, depth);
            for (u32 f = d->nodes.data[f1].next; f != JSON_NONE && !w->failed; f = d->nodes.data[f].next) {
                put_char(w, '\n');
                emit_field(w, d, f, indent + 1, indent + 2, false, depth);
            }
        }
    } else if (n->kind == JSON_ARRAY) {
        put_indent(w, indent);
        put_bytes(w, "- ", 2);
        if (n->count == 0) {
            put_bytes(w, "[]", 2);
        } else if (is_tabular_array(d, n)) {
            put_tabular_header_and_rows(w, d, n, indent + 1);
        } else if (is_primitive_array(d, n)) {
            put_primitive_array(w, d, n);
        } else {
            put_char(w, '[');
            put_u32(w, n->count);
            put_bytes(w, "]:", 2);
            for (u32 el = n->first; el != JSON_NONE && !w->failed; el = d->nodes.data[el].next) {
                put_char(w, '\n');
                emit_list_item(w, d, el, indent + 1, depth + 1);
            }
        }
    }
}

bool doc_to_toon(const JsonDoc* d, Vec<char>* out) {
    out->count = 0;
    if (!vec_reserve(out, 64)) return false;
    out->data[0] = 0;
    Writer w = { out, false };
    const JsonNode* root = json_node(d, 0);
    if (!root) return false;
    if (is_primitive(root->kind)) {
        put_primitive(&w, d, root);
    } else if (root->kind == JSON_OBJECT) {
        if (root->count == 0) put_bytes(&w, "{}", 2);
        else emit_object_fields(&w, d, 0, 0, 0);
    } else if (root->kind == JSON_ARRAY) {
        if (root->count == 0) {
            put_bytes(&w, "[]", 2);
        } else if (is_tabular_array(d, root)) {
            put_tabular_header_and_rows(&w, d, root, 1);
        } else if (is_primitive_array(d, root)) {
            put_primitive_array(&w, d, root);
        } else {
            put_char(&w, '[');
            put_u32(&w, root->count);
            put_bytes(&w, "]:", 2);
            for (u32 el = root->first; el != JSON_NONE && !w.failed; el = d->nodes.data[el].next) {
                put_char(&w, '\n');
                emit_list_item(&w, d, el, 1, 1);
            }
        }
    } else {
        w.failed = true;
    }
    if (w.failed) {
        out->count = 0;
        if (out->data) out->data[0] = 0;
        return false;
    }
    return true;
}

void emit_minified(Writer* w, const JsonDoc* d, u32 idx, u32 depth) {
    if (w->failed) return;
    if (depth > TOON_MAX_DEPTH) { w->failed = true; return; }
    const JsonNode* n = &d->nodes.data[idx];
    switch (n->kind) {
    case JSON_NULL: put_bytes(w, "null", 4); break;
    case JSON_FALSE: put_bytes(w, "false", 5); break;
    case JSON_TRUE: put_bytes(w, "true", 4); break;
    case JSON_NUMBER: put_bytes(w, d->strs.data + n->str, n->len); break;
    case JSON_STRING: put_quoted(w, d->strs.data + n->str, n->len); break;
    case JSON_ARRAY: {
        put_char(w, '[');
        bool comma = false;
        for (u32 ch = n->first; ch != JSON_NONE && !w->failed; ch = d->nodes.data[ch].next) {
            if (comma) put_char(w, ',');
            emit_minified(w, d, ch, depth + 1);
            comma = true;
        }
        put_char(w, ']');
        break;
    }
    case JSON_OBJECT: {
        put_char(w, '{');
        bool comma = false;
        for (u32 ch = n->first; ch != JSON_NONE && !w->failed; ch = d->nodes.data[ch].next) {
            if (comma) put_char(w, ',');
            const JsonNode* cn = &d->nodes.data[ch];
            put_quoted(w, cn->key == JSON_NONE ? "" : d->strs.data + cn->key, cn->klen);
            put_char(w, ':');
            emit_minified(w, d, ch, depth + 1);
            comma = true;
        }
        put_char(w, '}');
        break;
    }
    default: w->failed = true; break;
    }
}

bool doc_to_minified(const JsonDoc* d, Vec<char>* out) {
    out->count = 0;
    if (!vec_reserve(out, 64)) return false;
    out->data[0] = 0;
    Writer w = { out, false };
    emit_minified(&w, d, 0, 0);
    if (w.failed) {
        out->count = 0;
        if (out->data) out->data[0] = 0;
        return false;
    }
    return true;
}

}  // namespace

bool json_to_toon(const char* json, u32 len, Vec<char>* out) {
    if (!json || !out || !len) return false;
    JsonDoc doc = {};
    if (!json_parse(&doc, json, len)) {
        json_free(&doc);
        return false;
    }
    const bool ok = doc_to_toon(&doc, out);
    json_free(&doc);
    return ok;
}

bool json_to_toon_if_smaller(const char* text, u32 len, Vec<char>* out, u32 min_bytes) {
    if (!text || !out || len < min_bytes || !len) return false;
    u32 first = 0;
    while (first < len && is_ascii_ws(text[first])) ++first;
    if (first >= len || (text[first] != '{' && text[first] != '[')) return false;
    u32 last = len;
    while (last > first && is_ascii_ws(text[last - 1])) --last;
    const char open = text[first];
    const char close = text[last - 1];
    if ((open == '{' && close != '}') || (open == '[' && close != ']')) return false;

    JsonDoc doc = {};
    if (!json_parse(&doc, text, len)) {
        json_free(&doc);
        return false;
    }

    Vec<char> mini = {};
    Vec<char> toon = {};
    const bool mini_ok = doc_to_minified(&doc, &mini);
    const bool toon_ok = mini_ok && doc_to_toon(&doc, &toon);
    json_free(&doc);

    if (toon_ok && (u64)toon.count * 100 <= (u64)mini.count * 85 && toon.count < len) {
        vec_free(&mini);
        vec_free(out);
        *out = toon;
        return true;
    }
    vec_free(&toon);
    if (mini_ok && mini.count < len) {
        vec_free(out);
        *out = mini;
        return true;
    }
    vec_free(&mini);
    return false;
}
