// CDP envelope scanner (cdp_msg.h).
#include "browser/cdp_msg.h"
#include <string.h>

static u32 skip_ws(const char* s, u32 len, u32 i) {
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    return i;
}

// s[i] == '"'. Returns the index after the closing quote, ~0u when unterminated.
static u32 skip_string(const char* s, u32 len, u32 i) {
    for (++i; i < len; ++i) {
        if (s[i] == '\\') { ++i; continue; }
        if (s[i] == '"') return i + 1;
    }
    return ~0u;
}

u32 json_skip_value(const char* s, u32 len, u32 i) {
    i = skip_ws(s, len, i);
    if (i >= len) return ~0u;
    if (s[i] == '"') return skip_string(s, len, i);
    if (s[i] == '{' || s[i] == '[') {
        char stack[256];
        u32 depth = 0;
        for (; i < len; ++i) {
            const char c = s[i];
            if (c == '"') {
                i = skip_string(s, len, i);
                if (i == ~0u) return ~0u;
                --i;
            } else if (c == '{' || c == '[') {
                if (depth == sizeof(stack)) return ~0u;
                stack[depth++] = c == '{' ? '}' : ']';
            } else if (c == '}' || c == ']') {
                if (!depth || stack[depth - 1] != c) return ~0u;
                if (--depth == 0) return i + 1;
            }
        }
        return ~0u;
    }
    // number / true / false / null
    const u32 start = i;
    while (i < len && ((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'z') || s[i] == '-' || s[i] == '+' || s[i] == '.' || s[i] == 'E'))
        ++i;
    return i > start ? i : ~0u;
}

static bool key_is(const char* s, u32 off, u32 len, const char* key) {
    const u32 n = (u32)strlen(key);
    return len == n && memcmp(s + off, key, n) == 0;
}

bool cdp_msg_parse(const char* s, u32 len, CdpMsg* out) {
    *out = {};
    if (!s) return false;
    u32 i = skip_ws(s, len, 0);
    if (i >= len || s[i] != '{') return false;
    i = skip_ws(s, len, i + 1);
    if (i < len && s[i] == '}') return true;
    while (i < len) {
        if (s[i] != '"') return false;
        const u32 kend = skip_string(s, len, i);
        if (kend == ~0u) return false;
        const u32 koff = i + 1, klen = kend - i - 2;
        i = skip_ws(s, len, kend);
        if (i >= len || s[i] != ':') return false;
        const u32 voff = skip_ws(s, len, i + 1);
        const u32 vend = json_skip_value(s, len, voff);
        if (vend == ~0u) return false;
        const CdpSpan v = { voff, vend - voff };
        const bool is_str = s[voff] == '"';
        const CdpSpan inner = is_str ? CdpSpan{ voff + 1, v.len - 2 } : CdpSpan{ voff, 0 };
        if (key_is(s, koff, klen, "id")) {
            u64 id = 0;
            bool digits = v.len > 0;
            for (u32 k = 0; k < v.len; ++k) {
                const char c = s[voff + k];
                if (c < '0' || c > '9' || id > (~0ull - 9) / 10) { digits = false; break; }
                id = id * 10 + (u64)(c - '0');
            }
            out->has_id = digits;
            out->id = id;
        } else if (key_is(s, koff, klen, "method") && is_str) {
            out->method = inner;
        } else if (key_is(s, koff, klen, "result")) {
            out->result = v;
        } else if (key_is(s, koff, klen, "error")) {
            out->error = v;
        } else if (key_is(s, koff, klen, "params")) {
            out->params = v;
        } else if (key_is(s, koff, klen, "sessionId") && is_str) {
            out->session_id = inner;
        }
        i = skip_ws(s, len, vend);
        if (i < len && s[i] == ',') { i = skip_ws(s, len, i + 1); continue; }
        if (i < len && s[i] == '}') return true;
        return false;
    }
    return false;
}
