// web_fetch: GET a URL (https; http only for local dev servers), HTML converted to markdown, text passed through,
// binary refused. Bounded: 5 MB body (the rest is cut), 30 s overall, output capped at max_chars.
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "zc/str.h"
#include "zc/http.h"
#include "text/html2md.h"
#include "text/json2toon.h"
#include <windows.h>
#include <atomic>
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 FETCH_BODY_MAX = 5 * 1024 * 1024;
constexpr u32 FETCH_TIMEOUT_MS = 30000;
constexpr u64 FETCH_CHARS_DEFAULT = 100000;
constexpr u64 FETCH_CHARS_MIN = 1000;
constexpr u64 FETCH_CHARS_MAX = 1000000;
constexpr u32 URL_MAX = 4096;

struct Fetch {
    HANDLE done;
    HttpCall* call;
    Vec<char> body;
    char headers_ct[256];
    std::atomic<bool> cut, oom;     // set on a handler thread; the waiting loop cancels the call
    HttpResult result;
};

enum BodyKind : u8 { BODY_HTML, BODY_TEXT, BODY_BINARY };
}  // namespace

static void on_response(void* user, u32, const char* headers) {
    Fetch* f = (Fetch*)user;
    http_header_get(headers, "Content-Type", f->headers_ct, sizeof(f->headers_ct));
}

static void on_data(void* user, const char* bytes, u32 len) {
    Fetch* f = (Fetch*)user;
    if (f->cut || f->oom) return;
    if (f->body.count + len > FETCH_BODY_MAX) {
        len = FETCH_BODY_MAX - f->body.count;
        f->cut = true;
    }
    if (!vec_append(&f->body, bytes, len)) f->oom = true;
}

static void on_done(void* user, const HttpResult* r) {
    Fetch* f = (Fetch*)user;
    f->result = *r;
    SetEvent(f->done);
}

// Host part of an http(s) URL (no userinfo, no port; IPv6 keeps its brackets), lower case.
static bool url_host(const char* url, u32 scheme_len, char* out, u32 cap) {
    const char* a = url + scheme_len;
    const char* end = a;
    while (*end && *end != '/' && *end != '?' && *end != '#') ++end;
    const char* at = a;
    for (const char* p = a; p < end; ++p) {
        // Parsers disagree on these ("http://evil.com\@localhost/": WinHTTP may connect to evil.com).
        if (*p == '\\' || (u8)*p <= 0x20 || *p == 0x7F) return false;
        if (*p == '@') at = p + 1;
    }
    a = at;
    const char* h_end = a;
    if (*a == '[') {
        while (h_end < end && *h_end != ']') ++h_end;
        if (h_end < end) ++h_end;
    } else {
        while (h_end < end && *h_end != ':') ++h_end;
    }
    const u32 n = (u32)(h_end - a);
    if (!n || n >= cap) return false;
    for (u32 i = 0; i < n; ++i) out[i] = a[i] >= 'A' && a[i] <= 'Z' ? (char)(a[i] + 32) : a[i];
    out[n] = 0;
    return true;
}

static bool host_is_local(const char* h) {
    if (!strcmp(h, "localhost") || !strcmp(h, "[::1]")) return true;
    const u32 n = (u32)strlen(h);
    if (n > 10 && !strcmp(h + n - 10, ".localhost")) return true;
    if (strncmp(h, "127.", 4)) return false;
    for (const char* p = h + 4; *p; ++p)
        if (!((*p >= '0' && *p <= '9') || *p == '.')) return false;
    return true;
}

static bool ct_is(const char* ct, const char* prefix) { return !_strnicmp(ct, prefix, strlen(prefix)); }

static u8 body_kind(const char* ct, const Vec<char>* body) {
    if (ct_is(ct, "text/html") || ct_is(ct, "application/xhtml+xml")) return BODY_HTML;
    if (ct_is(ct, "text/") || ct_is(ct, "application/json") || ct_is(ct, "application/xml") ||
        ct_is(ct, "application/javascript") || ct_is(ct, "application/ecmascript") || ct_is(ct, "application/yaml") ||
        ct_is(ct, "application/x-yaml") || ct_is(ct, "application/toml") || ct_is(ct, "application/x-sh") ||
        ct_is(ct, "application/sql") || ct_is(ct, "application/graphql") || ct_is(ct, "application/x-ndjson"))
        return BODY_TEXT;
    char base[128];
    str_copy(base, sizeof(base), ct);
    if (char* semi = strchr(base, ';')) *semi = 0;
    if (strstr(base, "+json") || strstr(base, "+xml")) return BODY_TEXT;
    if (ct[0] && !ct_is(ct, "application/octet-stream")) return BODY_BINARY;
    // No (or a generic) type: sniff.
    const u32 n = body->count < 1024 ? body->count : 1024;
    if (text_is_binary(body->data, body->count < 8192 ? body->count : 8192)) return BODY_BINARY;
    for (u32 i = 0; i + 5 <= n; ++i)
        if (!_strnicmp(body->data + i, "<html", 5) || !_strnicmp(body->data + i, "<!doc", 5)) return BODY_HTML;
    return BODY_TEXT;
}

// Latin-1 / Windows-1252 bodies become UTF-8 (other charsets pass through as they are).
static void to_utf8(const char* ct, Vec<char>* body) {
    const char* cs = strstr(ct, "charset=");
    if (!cs) return;
    cs += 8;
    if (*cs == '"') ++cs;
    if (_strnicmp(cs, "iso-8859-1", 10) && _strnicmp(cs, "windows-1252", 12) && _strnicmp(cs, "latin1", 6)) return;
    const int wn = MultiByteToWideChar(1252, 0, body->data, (int)body->count, nullptr, 0);
    wchar_t* w = wn > 0 ? (wchar_t*)malloc((size_t)wn * sizeof(wchar_t)) : nullptr;
    if (!w) return;
    MultiByteToWideChar(1252, 0, body->data, (int)body->count, w, wn);
    const int un = WideCharToMultiByte(CP_UTF8, 0, w, wn, nullptr, 0, nullptr, nullptr);
    Vec<char> u = {};
    if (un > 0 && vec_reserve(&u, (u32)un + 1)) {
        WideCharToMultiByte(CP_UTF8, 0, w, wn, u.data, un, nullptr, nullptr);
        u.count = (u32)un;
        vec_free(body);
        *body = u;
    }
    free(w);
}

// Appends at most max_chars code points of s; returns the number of code points in s.
static u64 append_capped(ToolResult* out, const char* s, u32 len, u64 max_chars, bool* cut) {
    u64 chars = 0;
    u32 keep = len;
    *cut = false;
    for (u32 i = 0; i < len; ++i) {
        if (((u8)s[i] & 0xC0) == 0x80) continue;
        if (chars == max_chars && !*cut) {
            keep = i;
            *cut = true;
        }
        ++chars;
    }
    tres_append(out, s, keep);
    return chars;
}

// Converts multi-line NDJSON into tabular TOON by wrapping lines into a JSON array when TOON saves >= 15%.
static bool ndjson_to_toon(const char* text, u32 len, Vec<char>* out) {
    if (len < 256) return false;
    Vec<char> wrapped = {};
    if (!vec_reserve(&wrapped, len + 4)) return false;
    buf_append(&wrapped, "[", 1);
    u32 lines = 0;
    u32 pos = 0;
    while (pos < len) {
        u32 e = pos;
        while (e < len && text[e] != '\n') ++e;
        u32 a = pos, b = e;
        while (a < b && (text[a] == ' ' || text[a] == '\t' || text[a] == '\r')) ++a;
        while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\t' || text[b - 1] == '\r')) --b;
        if (b > a) {
            if (text[a] != '{' && text[a] != '[') { vec_free(&wrapped); return false; }
            if (lines) buf_append(&wrapped, ",", 1);
            buf_append(&wrapped, text + a, b - a);
            ++lines;
        }
        pos = e < len ? e + 1 : len;
    }
    if (lines < 2) { vec_free(&wrapped); return false; }
    buf_append(&wrapped, "]", 1);
    Vec<char> toon = {};
    const bool ok = json_to_toon(wrapped.data, wrapped.count, &toon) && (u64)toon.count * 100 <= (u64)len * 85 && toon.count < len;
    vec_free(&wrapped);
    if (!ok) { vec_free(&toon); return false; }
    vec_free(out);
    *out = toon;
    return true;
}

static void run_web_fetch(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    u32 ulen = 0;
    const char* url = targ_str(a, o, "url", &ulen);
    if (!url || !ulen) { tres_error(out, "Missing required argument: url"); return; }
    if (ulen >= URL_MAX || memchr(url, ' ', ulen) || memchr(url, '\n', ulen)) { tres_error(out, "Invalid URL"); return; }
    u64 max_chars = FETCH_CHARS_DEFAULT;
    if (targ_has(a, o, "max_chars") && !targ_u64(a, o, "max_chars", &max_chars)) { tres_error(out, "max_chars must be a positive number"); return; }
    if (max_chars < FETCH_CHARS_MIN) max_chars = FETCH_CHARS_MIN;
    if (max_chars > FETCH_CHARS_MAX) max_chars = FETCH_CHARS_MAX;
    const bool raw = targ_bool(a, o, "raw", false);
    char host[256];
    const bool https = !_strnicmp(url, "https://", 8), http = !_strnicmp(url, "http://", 7);
    if ((!https && !http) || !url_host(url, https ? 8 : 7, host, sizeof(host))) {
        tres_error(out, "Only https:// URLs can be fetched (http:// only for localhost): %s", url);
        return;
    }
    if (http && !host_is_local(host)) {
        tres_error(out, "Plain http:// is only allowed for local servers (localhost, 127.0.0.1, [::1]); use https:// for %s", host);
        return;
    }

    Fetch* f = (Fetch*)calloc(1, sizeof(Fetch));
    if (!f) { tres_error(out, "out of memory"); return; }
    f->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HttpRequest req = {};
    req.method = "GET";
    req.url = url;
    req.headers = "Accept: text/html,application/xhtml+xml,text/markdown;q=0.9,text/plain;q=0.9,application/json;q=0.8,*/*;q=0.5\r\n";
    req.connect_timeout_ms = FETCH_TIMEOUT_MS;
    req.idle_timeout_ms = FETCH_TIMEOUT_MS;
    const HttpHandlers h = { f, on_response, on_data, on_done };
    f->call = f->done ? http_start(&req, &h) : nullptr;
    if (!f->call) {
        if (f->done) CloseHandle(f->done);
        free(f);
        tres_error(out, "out of memory");
        return;
    }
    const u64 deadline = GetTickCount64() + FETCH_TIMEOUT_MS;
    bool cancel_sent = false, timed_out = false;
    while (WaitForSingleObject(f->done, 50) == WAIT_TIMEOUT) {
        if (cancel_sent) continue;
        if (f->cut || f->oom || tool_cancelled(ctx) || GetTickCount64() > deadline) {
            timed_out = !f->cut && !f->oom && !tool_cancelled(ctx);
            http_cancel(f->call);
            cancel_sent = true;
        }
    }
    http_release(f->call);
    CloseHandle(f->done);
    const HttpResult r = f->result;

    if (tool_cancelled(ctx)) {
        tres_error(out, "Cancelled");
    } else if (f->oom) {
        tres_error(out, "out of memory");
    } else if (timed_out || r.timed_out) {
        tres_error(out, "Timed out after %u s fetching %s", FETCH_TIMEOUT_MS / 1000, url);
    } else if (!r.status || (r.win32_error && !f->cut)) {
        tres_error(out, "Fetching %s failed: %s", url, r.error[0] ? r.error : "no response");
    } else {
        const u8 kind = body_kind(f->headers_ct, &f->body);
        tres_printf(out, "URL: %s\nStatus: %u\nContent-Type: %s\n", url, r.status, f->headers_ct[0] ? f->headers_ct : "(none)");
        if (f->cut) tres_printf(out, "Note: the response is larger than %u MB; only its start was read.\n", FETCH_BODY_MAX / (1024 * 1024));
        if (kind == BODY_BINARY) {
            tres_printf(out, "\nBinary content (%u bytes) not shown. Download it with curl in the shell if you need the file.", f->body.count);
        } else {
            to_utf8(f->headers_ct, &f->body);
            Vec<char> md = {};
            const char* text = f->body.data ? f->body.data : "";
            u32 len = f->body.count;
            if (kind == BODY_HTML) {
                Html2MdOpts opts = {};
                opts.base_url = url;
                if (html_to_markdown(text, len, &opts, &md)) {
                    text = md.data ? md.data : "";
                    len = md.count;
                }
            } else if (kind == BODY_TEXT && !raw) {
                if (json_to_toon_if_smaller(text, len, &md) || (ct_is(f->headers_ct, "application/x-ndjson") && ndjson_to_toon(text, len, &md))) {
                    text = md.data ? md.data : "";
                    len = md.count;
                }
            }
            tres_append(out, "\n", 1);
            bool cut = false;
            const u64 total = append_capped(out, text, len, max_chars, &cut);
            if (cut)
                tres_printf(out, "\n\n[Content cut at %llu of %llu characters. Call again with a larger max_chars (up to %llu) to see more.]",
                            (unsigned long long)max_chars, (unsigned long long)total, (unsigned long long)FETCH_CHARS_MAX);
            if (!len) tres_printf(out, "(empty body)");
            vec_free(&md);
        }
        if (r.status >= 400) out->is_error = true;
    }
    vec_free(&f->body);
    free(f);
}

static const ToolDef s_web_fetch = {
    "web_fetch",
    "Fetch an HTTPS URL (http:// for localhost only). HTML is converted to markdown, large JSON is compacted to TOON "
    "unless raw is true, and binary files are refused. Caps: 5 MB body, 30 s timeout, max_chars output (default 100000). "
    "Use browser tools for JS-rendered or authenticated pages.",
    R"J({"type":"object","properties":{)J"
    R"J("url":{"type":"string","description":"https:// URL (http:// for localhost only)"},)J"
    R"J("max_chars":{"type":"integer","description":"Max output characters (default 100000, max 1000000)"},)J"
    R"J("raw":{"type":"boolean","description":"Return JSON verbatim without TOON conversion"}},)J"
    R"J("required":["url"]})J",
    TOOL_NETWORK,
    nullptr,
    run_web_fetch,
};
TOOL_REGISTER(s_web_fetch);
