// CDP results for the browser tools (cdp_results.h).
#include "browser/cdp_results.h"
#include "browser/cdp_msg.h"
#include "text/json2toon.h"
#include "zc/json.h"
#include "zc/str.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static u32 skip_ws(const char* s, u32 len, u32 i) {
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    return i;
}

// Raw value span of member `key` of the object starting at s[i]. False when absent / malformed.
static bool member_span(const char* s, u32 len, u32 i, const char* key, u32* vs, u32* ve) {
    i = skip_ws(s, len, i);
    if (i >= len || s[i] != '{') return false;
    ++i;
    const size_t kn = strlen(key);
    for (;;) {
        i = skip_ws(s, len, i);
        if (i >= len || s[i] != '"') return false;
        const u32 ke = json_skip_value(s, len, i);
        if (ke == ~0u) return false;
        const bool match = ke - i - 2 == kn && !memcmp(s + i + 1, key, kn);
        i = skip_ws(s, len, ke);
        if (i >= len || s[i] != ':') return false;
        const u32 a = skip_ws(s, len, i + 1);
        const u32 b = json_skip_value(s, len, a);
        if (b == ~0u) return false;
        if (match) {
            *vs = a;
            *ve = b;
            return true;
        }
        i = skip_ws(s, len, b);
        if (i < len && s[i] == ',') { ++i; continue; }
        return false;
    }
}

static f64 num(const JsonDoc* d, u32 n) {
    const JsonNode* x = json_node(d, n);
    return x && x->kind == JSON_NUMBER ? x->num : 0.0;
}

bool cdp_box_rect(const char* json, u32 len, bool border, CdpRect* out) {
    *out = {};
    JsonDoc d = {};
    bool ok = false;
    if (json_parse(&d, json, len)) {
        u32 model = json_get(&d, 0, "model");
        if (model == JSON_NONE) model = json_get(&d, json_get(&d, 0, "result"), "model");
        const u32 q = json_get(&d, model, border ? "border" : "content");
        const JsonNode* qn = json_node(&d, q);
        if (qn && qn->kind == JSON_ARRAY && qn->count == 8) {
            f64 minx = 1e300, miny = 1e300, maxx = -1e300, maxy = -1e300;
            u32 i = 0;
            bool nums = true;
            for (u32 c = qn->first; c != JSON_NONE; c = json_node(&d, c)->next, ++i) {
                if (json_kind(&d, c) != JSON_NUMBER) nums = false;
                const f64 v = num(&d, c);
                if (i % 2 == 0) { minx = v < minx ? v : minx; maxx = v > maxx ? v : maxx; }
                else { miny = v < miny ? v : miny; maxy = v > maxy ? v : maxy; }
            }
            if (nums && maxx - minx > 0.0 && maxy - miny > 0.0 && maxx - minx < 1e7 && maxy - miny < 1e7) {
                *out = { minx, miny, maxx - minx, maxy - miny };
                ok = true;
            }
        }
    }
    json_free(&d);
    return ok;
}

bool cdp_layout_metrics(const char* json, u32 len, CdpLayout* out) {
    *out = {};
    JsonDoc d = {};
    bool ok = false;
    if (json_parse(&d, json, len)) {
        const u32 vv = json_get(&d, 0, "cssVisualViewport");
        const u32 cs = json_get(&d, 0, "cssContentSize");
        if (json_kind(&d, vv) == JSON_OBJECT && json_kind(&d, cs) == JSON_OBJECT) {
            out->page_x = num(&d, json_get(&d, vv, "pageX"));
            out->page_y = num(&d, json_get(&d, vv, "pageY"));
            out->view_w = num(&d, json_get(&d, vv, "clientWidth"));
            out->view_h = num(&d, json_get(&d, vv, "clientHeight"));
            out->content_w = num(&d, json_get(&d, cs, "width"));
            out->content_h = num(&d, json_get(&d, cs, "height"));
            ok = out->view_w > 0 && out->view_h > 0;
        }
    }
    json_free(&d);
    return ok;
}

bool text_cap(Vec<char>* v, u32 start, u32 max_bytes, const char* note) {
    if (v->count < start || v->count - start <= max_bytes) return false;
    u32 n = start + max_bytes;
    while (n > start && ((u8)v->data[n] & 0xC0) == 0x80) --n;
    v->count = n;
    if (note) buf_append(v, note, (u32)strlen(note));
    if (vec_reserve(v, v->count + 1)) v->data[v->count] = 0;
    return true;
}

void cdp_eval_text(const char* json, u32 len, u32 max_bytes, Vec<char>* out, bool* is_error) {
    *is_error = false;
    const u32 start = out->count;
    JsonDoc d = {};
    if (!json_parse(&d, json, len) || json_kind(&d, 0) != JSON_OBJECT) {
        buf_append(out, "(unreadable result)", 19);
        *is_error = true;
        json_free(&d);
        return;
    }
    const u32 exc = json_get(&d, 0, "exceptionDetails");
    const u32 res = json_get(&d, 0, "result");
    if (json_kind(&d, exc) == JSON_OBJECT) {
        *is_error = true;
        const char* desc = json_str(&d, json_get(&d, json_get(&d, exc, "exception"), "description"));
        const char* text = json_str(&d, json_get(&d, exc, "text"));
        const char* val = json_str(&d, json_get(&d, json_get(&d, exc, "exception"), "value"));
        buf_printf(out, "%s", *desc ? desc : *val ? val : *text ? text : "exception");
        if (*desc && *text && strncmp(desc, text, strlen(text)) != 0 && strcmp(text, "Uncaught") != 0) buf_printf(out, " (%s)", text);
    } else if (json_kind(&d, res) == JSON_OBJECT) {
        const char* type = json_str(&d, json_get(&d, res, "type"));
        const char* subtype = json_str(&d, json_get(&d, res, "subtype"));
        const char* desc = json_str(&d, json_get(&d, res, "description"));
        const u32 value = json_get(&d, res, "value");
        const char* unser = json_str(&d, json_get(&d, res, "unserializableValue"));
        if (!strcmp(type, "undefined")) buf_append(out, "undefined", 9);
        else if (*unser) buf_append(out, unser, (u32)strlen(unser));
        else if (!strcmp(subtype, "node") && *desc) buf_printf(out, "%s", desc);
        else if (json_kind(&d, value) == JSON_STRING) buf_append(out, json_str(&d, value), json_node(&d, value)->len);
        else if (value != JSON_NONE) {
            // The raw JSON text of result.value (compacted to TOON when it saves meaningfully).
            u32 rs, re, vs, ve;
            if (member_span(json, len, 0, "result", &rs, &re) && member_span(json, re, rs, "value", &vs, &ve)) {
                Vec<char> compact = {};
                if (json_to_toon_if_smaller(json + vs, ve - vs, &compact)) {
                    buf_append(out, compact.data, compact.count);
                    vec_free(&compact);
                } else {
                    buf_append(out, json + vs, ve - vs);
                }
            }
        } else {
            buf_printf(out, "%s", *desc ? desc : type);
        }
    } else {
        buf_append(out, "(no result)", 11);
    }
    json_free(&d);
    char note[96];
    snprintf(note, sizeof(note), "\n[result cut at %u bytes]", max_bytes);
    if (!text_cap(out, start, max_bytes, note) && vec_reserve(out, out->count + 1)) out->data[out->count] = 0;
}

static bool icontains(const char* s, const char* w) {
    const size_t n = strlen(w);
    for (; *s; ++s) {
        size_t i = 0;
        while (i < n && s[i]) {
            char a = s[i], b = w[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
            ++i;
        }
        if (i == n) return true;
    }
    return false;
}

void cdp_error_text(const char* json, u32 len, char* out, u32 cap, bool* stale_ref) {
    if (stale_ref) *stale_ref = false;
    JsonDoc d = {};
    if (!json_parse(&d, json, len) || json_kind(&d, 0) != JSON_OBJECT) {
        str_copy(out, cap, "unknown error");
        json_free(&d);
        return;
    }
    const char* msg = json_str(&d, json_get(&d, 0, "message"));
    const char* data = json_str(&d, json_get(&d, 0, "data"));
    if (*data && strcmp(data, msg) != 0) snprintf(out, cap, "%s (%s)", *msg ? msg : "error", data);
    else str_copy(out, cap, *msg ? msg : "error");
    // Chromium: "No node with given id found", "No node found for given backend id", "Could not find node with
    // given id", "Node with given id does not belong to the document", "Cannot find context with specified id".
    if (stale_ref)
        *stale_ref = icontains(out, "no node") || icontains(out, "could not find node") || icontains(out, "does not belong to the document") ||
                     icontains(out, "node is detached") || icontains(out, "node not found");
    json_free(&d);
}

f64 shot_scale(f64 w, f64 h, u32 max_side, u64 max_pixels) {
    if (w <= 0 || h <= 0) return 1.0;
    f64 s = 1.0;
    const f64 side = w > h ? w : h;
    if (max_side && side > max_side) s = (f64)max_side / side;
    if (max_pixels && w * h * s * s > (f64)max_pixels) s = sqrt((f64)max_pixels / (w * h));
    return s;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool png_size_b64(const char* b64, u32 len, u32* w, u32* h) {
    if (len < 32) return false;
    u8 b[24];
    for (u32 i = 0; i < 8; ++i) {
        int v[4];
        for (u32 k = 0; k < 4; ++k)
            if ((v[k] = b64_val(b64[i * 4 + k])) < 0) return false;
        b[i * 3] = (u8)((v[0] << 2) | (v[1] >> 4));
        b[i * 3 + 1] = (u8)((v[1] << 4) | (v[2] >> 2));
        b[i * 3 + 2] = (u8)((v[2] << 6) | v[3]);
    }
    static const u8 SIG[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    if (memcmp(b, SIG, 8) != 0 || memcmp(b + 12, "IHDR", 4) != 0) return false;
    *w = ((u32)b[16] << 24) | ((u32)b[17] << 16) | ((u32)b[18] << 8) | b[19];
    *h = ((u32)b[20] << 24) | ((u32)b[21] << 16) | ((u32)b[22] << 8) | b[23];
    return true;
}

// Appends at most `max` bytes of `s` (UTF-8 safe, "…" when cut) with quotes / newlines flattened.
static void put_short(char* out, u32 cap, const char* s, u32 max) {
    u32 n = (u32)strlen(out), i = 0;
    for (; s[i] && i < max && n + 4 < cap; ++i) {
        char c = s[i];
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        out[n++] = c == '"' ? '\'' : c;
    }
    if (s[i]) {
        while (n > 0 && ((u8)out[n - 1] & 0xC0) == 0x80) --n;   // drop a partial code point...
        if (n > 0 && ((u8)out[n - 1] & 0xC0) == 0xC0) --n;      // ...and its lead byte
        if (n + 4 < cap) { memcpy(out + n, "\xE2\x80\xA6", 3); n += 3; }
    }
    out[n] = 0;
}

bool cdp_node_label(const char* json, u32 len, char* out, u32 cap) {
    if (!cap) return false;
    out[0] = 0;
    JsonDoc d = {};
    bool ok = false;
    if (json_parse(&d, json, len)) {
        const u32 node = json_get(&d, 0, "node");
        u64 type = 0;
        json_u64(&d, json_get(&d, node, "nodeType"), &type);
        if (type == 3) {
            str_copy(out, cap, "text \"");
            put_short(out, cap, json_str(&d, json_get(&d, node, "nodeValue")), 40);
            str_append(out, cap, "\"");
            ok = true;
        } else if (type) {
            const char* name = json_str(&d, json_get(&d, node, "localName"));
            if (!*name) name = json_str(&d, json_get(&d, node, "nodeName"));
            str_copy(out, cap, "<");
            put_short(out, cap, *name ? name : "node", 32);
            const u32 attrs = json_get(&d, node, "attributes");
            static const char* const SHOW[] = { "type", "name", "role", "aria-label", "placeholder", "href", "value" };
            const char* id = "";
            if (json_kind(&d, attrs) == JSON_ARRAY) {
                for (u32 a = json_node(&d, attrs)->first; a != JSON_NONE; a = json_node(&d, a)->next) {
                    const u32 v = json_node(&d, a)->next;
                    if (v == JSON_NONE) break;
                    if (!strcmp(json_str(&d, a), "id")) id = json_str(&d, v);
                    a = v;
                }
                if (*id) { str_append(out, cap, "#"); put_short(out, cap, id, 32); }
                for (const char* want : SHOW)
                    for (u32 a = json_node(&d, attrs)->first; a != JSON_NONE; a = json_node(&d, a)->next) {
                        const u32 v = json_node(&d, a)->next;
                        if (v == JSON_NONE) break;
                        if (!strcmp(json_str(&d, a), want)) {
                            str_append(out, cap, " ");
                            str_append(out, cap, want);
                            str_append(out, cap, "=");
                            put_short(out, cap, json_str(&d, v), 40);
                        }
                        a = v;
                    }
            }
            str_append(out, cap, ">");
            ok = true;
        }
    }
    json_free(&d);
    return ok;
}

void js_string(Vec<char>* out, const char* s) {
    buf_append(out, "\"", 1);
    json_escape(out, s, (u32)strlen(s));
    buf_append(out, "\"", 1);
}
