// MCP streamable HTTP transport (see client.h): one POST per message; the reply is application/json or an SSE
// stream (notifications, then the response). Modern requests mirror method / name / x-mcp-header parameters into
// headers; legacy sessions carry Mcp-Session-Id, may open a GET stream and end with DELETE.
#include "agent/fsutil.h"
#include "mcp/client_internal.h"
#include "net/http.h"
#include "net/sse.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr u32 MAX_INFLIGHT = JRPC_MAX_PENDING + 8;

struct HttpReq {
    McpClient* c;
    HttpCall* call;
    u64 id;                 // request id; 0 = notification / response / GET
    bool is_get, is_init;
    u32 status;
    bool sse;
    SseParser sp;
    Vec<char> body;
    bool too_big;
    u32 refs;               // in-flight table holders (guarded by McpHttp.lock)
    bool done;
};

}  // namespace

struct McpHttp {
    char url[2048];
    Vec<char> headers;      // the user's extra headers
    char session_id[256];   // legacy
    SRWLOCK lock;           // inflight, session_id, get_*
    HttpReq* inflight[MAX_INFLIGHT];
    HANDLE idle;            // set while nothing is in flight
    u32 active;
    bool get_open, get_unsupported;
    u32 get_failures;
};

static void req_free(HttpReq* r) {
    if (r->sse) sse_free(&r->sp);
    vec_free(&r->body);
    free(r);
}

// Drops the request from the table (on_done) or a holder's ref (abandon); the last one releases the call.
static void req_unref(McpHttp* h, HttpReq* r, bool from_done) {
    bool release = false;
    AcquireSRWLockExclusive(&h->lock);
    if (from_done) {
        r->done = true;
        for (u32 i = 0; i < MAX_INFLIGHT; ++i)
            if (h->inflight[i] == r) h->inflight[i] = nullptr;
    } else {
        --r->refs;
    }
    release = r->done && !r->refs;
    ReleaseSRWLockExclusive(&h->lock);
    if (!release) return;
    http_release(r->call);
    req_free(r);
    AcquireSRWLockExclusive(&h->lock);
    if (h->active && !--h->active) SetEvent(h->idle);
    ReleaseSRWLockExclusive(&h->lock);
}

static void on_sse(void* user, const SseEvent* ev) {
    HttpReq* r = (HttpReq*)user;
    if (ev->data_len) jrpc_receive(r->c->conn, ev->data, ev->data_len);
}

static void on_response(void* user, u32 status, const char* headers) {
    HttpReq* r = (HttpReq*)user;
    r->status = status;
    char ct[128] = "";
    http_header_get(headers, "Content-Type", ct, sizeof(ct));
    if (strstr(ct, "text/event-stream")) {
        r->sse = true;
        sse_init(&r->sp);
    }
    if (r->is_init) {
        char sid[256] = "";
        if (http_header_get(headers, "Mcp-Session-Id", sid, sizeof(sid)) && sid[0]) {
            bool ok = true;     // visible ASCII only (it goes back into a header)
            for (const char* p = sid; *p; ++p) ok = ok && *p > 0x20 && *p < 0x7F;
            if (ok) {
                AcquireSRWLockExclusive(&r->c->http->lock);
                strncpy_s(r->c->http->session_id, sid, _TRUNCATE);
                ReleaseSRWLockExclusive(&r->c->http->lock);
            }
        }
    }
}

static void on_data(void* user, const char* bytes, u32 len) {
    HttpReq* r = (HttpReq*)user;
    if (r->sse) {
        sse_feed(&r->sp, bytes, len, on_sse, r);
    } else if (!r->too_big) {
        if (r->body.count + len > JRPC_MAX_MESSAGE) r->too_big = true;
        else buf_append(&r->body, bytes, len);
    }
}

static void on_done(void* user, const HttpResult* res) {
    HttpReq* r = (HttpReq*)user;
    McpClient* c = r->c;
    if (r->sse) sse_finish(&r->sp, on_sse, r);
    else if (r->body.count && !r->too_big) jrpc_receive(c->conn, r->body.data, r->body.count);
    if (r->is_get) {
        AcquireSRWLockExclusive(&c->http->lock);
        c->http->get_open = false;
        if (r->status == 405 || r->status == 404 || r->status == 400) c->http->get_unsupported = true;
        else if (res->win32_error || r->status >= 300) ++c->http->get_failures;
        else c->http->get_failures = 0;
        ReleaseSRWLockExclusive(&c->http->lock);
    }
    if (r->id && jrpc_pending(c->conn, r->id)) {
        char msg[400];
        if (res->cancelled) snprintf(msg, sizeof(msg), "request cancelled");
        else if (res->win32_error) snprintf(msg, sizeof(msg), "%s", res->error);
        else if (r->too_big) snprintf(msg, sizeof(msg), "response larger than %u bytes", JRPC_MAX_MESSAGE);
        else if (r->status < 200 || r->status >= 300) snprintf(msg, sizeof(msg), "HTTP %u", r->status);
        else snprintf(msg, sizeof(msg), "the response ended without a reply");
        jrpc_fail(c->conn, r->id, msg);
    }
    // Legacy: a 404 on a request carrying the session id means the session is gone.
    bool expired = false;
    if (r->status == 404 && !r->is_init && c->era == MCP_ERA_LEGACY) {
        AcquireSRWLockShared(&c->http->lock);
        expired = c->http->session_id[0] != 0;
        ReleaseSRWLockShared(&c->http->lock);
    }
    if (expired) mcp_client_on_transport_closed(c, "the server ended the session (HTTP 404)");
    req_unref(c->http, r, true);
}

// ---- header values ----

// Plain when visible ASCII without edge whitespace and not the sentinel form, else "=?base64?...?=".
static void header_value(Vec<char>* out, const char* v, u32 len) {
    bool plain = len > 0 && v[0] != ' ' && v[0] != '\t' && v[len - 1] != ' ' && v[len - 1] != '\t';
    for (u32 i = 0; i < len && plain; ++i) plain = (u8)v[i] >= 0x20 && (u8)v[i] <= 0x7E;
    if (plain && len >= 11 && !strncmp(v, "=?base64?", 9) && !strncmp(v + len - 2, "?=", 2)) plain = false;
    if (plain) {
        buf_append(out, v, len);
        return;
    }
    buf_append(out, "=?base64?", 9);
    Vec<char> b = {};
    base64_encode(v, len, &b);
    if (b.count) buf_append(out, b.data, b.count);
    vec_free(&b);
    buf_append(out, "?=", 2);
}

static void add_param_headers(McpClient* c, Vec<char>* hdr, const JsonDoc* d, const char* tool, u32 args) {
    AcquireSRWLockShared((SRWLOCK*)&c->lock);
    for (u32 i = 0; i < c->hparams.count; ++i) {
        const McpHeaderParam* p = &c->hparams.data[i];
        if (strcmp(p->tool, tool)) continue;
        u32 node = args;
        char seg[256];
        const char* s = p->path;
        while (node != JSON_NONE && *s) {
            const char* e = strchr(s, '\x1f');
            const u32 n = e ? (u32)(e - s) : (u32)strlen(s);
            memcpy(seg, s, n);
            seg[n] = 0;
            node = json_get(d, node, seg);
            s = e ? e + 1 : s + n;
        }
        const JsonNode* v = json_node(d, node);
        if (!v || v->kind == JSON_NULL || v->kind == JSON_ARRAY || v->kind == JSON_OBJECT) continue;
        buf_printf(hdr, "Mcp-Param-%s: ", p->header);
        if (v->kind == JSON_STRING) header_value(hdr, d->strs.data + v->str, v->len);
        else if (v->kind == JSON_NUMBER) buf_append(hdr, d->strs.data + v->str, v->len);
        else buf_append(hdr, v->kind == JSON_TRUE ? "true" : "false", v->kind == JSON_TRUE ? 4 : 5);
        buf_append(hdr, "\r\n", 2);
    }
    ReleaseSRWLockShared((SRWLOCK*)&c->lock);
}

static void common_headers(McpClient* c, Vec<char>* hdr, bool legacy, bool with_version) {
    McpHttp* h = c->http;
    if (h->headers.count) buf_append(hdr, h->headers.data, h->headers.count);
    if (legacy) {
        AcquireSRWLockShared(&h->lock);
        if (h->session_id[0]) buf_printf(hdr, "Mcp-Session-Id: %s\r\n", h->session_id);
        ReleaseSRWLockShared(&h->lock);
        if (with_version && c->version[0]) buf_printf(hdr, "MCP-Protocol-Version: %s\r\n", c->version);
    } else {
        buf_printf(hdr, "MCP-Protocol-Version: %s\r\n", MCP_VERSION_MODERN);
    }
}

static bool start_req(McpClient* c, HttpReq* r, const char* method, const char* hdr, const char* body, u32 body_len,
                      u32 idle_ms) {
    McpHttp* h = c->http;
    bool slot = false;
    AcquireSRWLockExclusive(&h->lock);
    for (u32 i = 0; i < MAX_INFLIGHT && !slot; ++i) {
        if (!h->inflight[i]) {
            h->inflight[i] = r;
            slot = true;
        }
    }
    if (slot && !h->active++) ResetEvent(h->idle);
    ReleaseSRWLockExclusive(&h->lock);
    if (!slot) {
        req_free(r);
        return false;
    }
    HttpRequest q = {};
    q.method = method;
    q.url = h->url;
    q.headers = hdr;
    q.body = body;
    q.body_len = body_len;
    q.connect_timeout_ms = 15000;
    q.idle_timeout_ms = idle_ms;
    q.max_response_bytes = 0;   // SSE streams are long; our own limits apply per message
    HttpHandlers hh = { r, on_response, on_data, on_done };
    r->refs = 1;            // ours until r->call is published (on_done may run on another thread first)
    HttpCall* call = http_start(&q, &hh);
    if (!call) {
        AcquireSRWLockExclusive(&h->lock);
        for (u32 i = 0; i < MAX_INFLIGHT; ++i)
            if (h->inflight[i] == r) h->inflight[i] = nullptr;
        if (h->active && !--h->active) SetEvent(h->idle);
        ReleaseSRWLockExclusive(&h->lock);
        req_free(r);
        return false;
    }
    AcquireSRWLockExclusive(&h->lock);
    r->call = call;
    ReleaseSRWLockExclusive(&h->lock);
    req_unref(h, r, false);
    return true;
}

static void open_get_locked_out(McpClient* c);

static bool http_send(void* user, const JrpcOutMsg* m) {
    McpClient* c = (McpClient*)user;
    if (c->closing) return false;
    const bool init = m->method && !strcmp(m->method, "initialize");
    const bool legacy = init || c->era == MCP_ERA_LEGACY || !m->method;
    Vec<char> hdr = {};
    static const char k_base[] = "Content-Type: application/json\r\nAccept: application/json, text/event-stream\r\n";
    buf_append(&hdr, k_base, (u32)sizeof(k_base) - 1);
    common_headers(c, &hdr, legacy, !init);
    if (!legacy && m->method) {
        Vec<char> v = {};
        header_value(&v, m->method, (u32)strlen(m->method));
        buf_printf(&hdr, "Mcp-Method: %s\r\n", v.data ? v.data : "");
        vec_free(&v);
        const bool by_name = !strcmp(m->method, "tools/call") || !strcmp(m->method, "prompts/get");
        if (by_name || !strcmp(m->method, "resources/read")) {
            JsonDoc d = {};
            if (json_parse(&d, m->json, m->len)) {
                const u32 params = json_get(&d, 0, "params");
                const u32 name = json_get(&d, params, by_name ? "name" : "uri");
                if (json_kind(&d, name) == JSON_STRING) {
                    buf_append(&hdr, "Mcp-Name: ", 10);
                    header_value(&hdr, json_str(&d, name), d.nodes.data[name].len);
                    buf_append(&hdr, "\r\n", 2);
                    if (!strcmp(m->method, "tools/call"))
                        add_param_headers(c, &hdr, &d, json_str(&d, name), json_get(&d, params, "arguments"));
                }
            }
            json_free(&d);
        }
    }
    HttpReq* r = (HttpReq*)calloc(1, sizeof(HttpReq));
    bool ok = false;
    if (r && hdr.data) {
        r->c = c;
        r->id = m->is_request ? m->id : 0;
        r->is_init = init;
        ok = start_req(c, r, "POST", hdr.data, m->json, m->len, 0);
    } else {
        free(r);
    }
    vec_free(&hdr);
    if (ok && c->era == MCP_ERA_LEGACY && !init) open_get_locked_out(c);
    return ok;
}

static void http_abandon(void* user, u64 id, bool timed_out) {
    McpClient* c = (McpClient*)user;
    McpHttp* h = c->http;
    HttpReq* r = nullptr;
    AcquireSRWLockExclusive(&h->lock);
    for (u32 i = 0; i < MAX_INFLIGHT && !r; ++i) {
        if (h->inflight[i] && h->inflight[i]->id == id && h->inflight[i]->call) {
            r = h->inflight[i];
            ++r->refs;
        }
    }
    ReleaseSRWLockExclusive(&h->lock);
    if (c->era == MCP_ERA_LEGACY) {     // legacy servers expect the notification; modern ones see the stream close
        char p[160];
        const int n = snprintf(p, sizeof(p), "{\"requestId\":%llu,\"reason\":\"%s\"}", (unsigned long long)id,
                               timed_out ? "timed out" : "cancelled by the user");
        if (n > 0 && (u32)n < sizeof(p)) jrpc_notify(c->conn, "notifications/cancelled", p, (u32)n);
    }
    if (r) {
        http_cancel(r->call);
        req_unref(h, r, false);
    }
}

// Legacy GET stream for server-initiated messages: opened once the session exists, reopened lazily (bounded).
static void open_get_locked_out(McpClient* c) {
    McpHttp* h = c->http;
    AcquireSRWLockExclusive(&h->lock);
    const bool want = !h->get_open && !h->get_unsupported && h->get_failures < 5 && !c->closing;
    if (want) h->get_open = true;
    ReleaseSRWLockExclusive(&h->lock);
    if (!want) return;
    Vec<char> hdr = {};
    static const char k_accept[] = "Accept: text/event-stream\r\n";
    buf_append(&hdr, k_accept, (u32)sizeof(k_accept) - 1);
    common_headers(c, &hdr, true, true);
    HttpReq* r = (HttpReq*)calloc(1, sizeof(HttpReq));
    bool ok = false;
    if (r && hdr.data) {
        r->c = c;
        r->is_get = true;
        ok = start_req(c, r, "GET", hdr.data, nullptr, 0, 0);
    } else {
        free(r);
    }
    vec_free(&hdr);
    if (!ok) {
        AcquireSRWLockExclusive(&h->lock);
        h->get_open = false;
        ++h->get_failures;
        ReleaseSRWLockExclusive(&h->lock);
    }
}

void mcp_http_open_get(McpClient* c) {
    open_get_locked_out(c);
}

bool mcp_http_start(McpClient* c, const McpClientOpts* o, char* err, u32 cap) {
    if (strncmp(o->url, "http://", 7) && strncmp(o->url, "https://", 8)) {
        snprintf(err, cap, "the MCP url must start with http:// or https://");
        return false;
    }
    McpHttp* h = (McpHttp*)calloc(1, sizeof(McpHttp));
    if (!h) {
        snprintf(err, cap, "out of memory");
        return false;
    }
    c->http = h;
    InitializeSRWLock(&h->lock);
    strncpy_s(h->url, o->url, _TRUNCATE);
    if (o->headers && *o->headers) {
        buf_append(&h->headers, o->headers, (u32)strlen(o->headers));
        if (h->headers.data[h->headers.count - 1] != '\n') buf_append(&h->headers, "\r\n", 2);
    }
    h->idle = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    JrpcHandlers jh = {};
    jh.user = c;
    jh.send = http_send;
    jh.on_request = mcp_client_on_request;
    jh.on_notification = mcp_client_on_notification;
    jh.on_abandon = http_abandon;
    c->conn = jrpc_open(&jh);
    if (!h->idle || !c->conn) {
        snprintf(err, cap, "out of memory");
        return false;
    }
    return true;
}

void mcp_http_shutdown(McpClient* c) {
    McpHttp* h = c->http;
    if (!h) return;
    if (c->conn) jrpc_close(c->conn, "the client closed the connection");
    // Abort everything in flight and wait (bounded) for the handlers to finish.
    for (u32 round = 0; round < 3; ++round) {
        HttpReq* list[MAX_INFLIGHT];
        u32 n = 0;
        AcquireSRWLockExclusive(&h->lock);
        for (u32 i = 0; i < MAX_INFLIGHT; ++i) {
            HttpReq* r = h->inflight[i];
            if (r && r->call) {
                ++r->refs;
                list[n++] = r;
            }
        }
        ReleaseSRWLockExclusive(&h->lock);
        for (u32 i = 0; i < n; ++i) {
            http_cancel(list[i]->call);
            req_unref(h, list[i], false);
        }
        if (WaitForSingleObject(h->idle, 2000) == WAIT_OBJECT_0) break;
    }
    // Legacy: end the session.
    char sid[256];
    AcquireSRWLockShared(&h->lock);
    strncpy_s(sid, h->session_id, _TRUNCATE);
    ReleaseSRWLockShared(&h->lock);
    if (sid[0]) {
        Vec<char> hdr = {};
        common_headers(c, &hdr, true, true);
        HttpRequest q = {};
        q.method = "DELETE";
        q.url = h->url;
        q.headers = hdr.data;
        q.connect_timeout_ms = 3000;
        q.idle_timeout_ms = 3000;
        q.max_response_bytes = 64 * 1024;
        Vec<char> body = {};
        HttpResult res = {};
        http_request_sync(&q, &body, &res);
        vec_free(&body);
        vec_free(&hdr);
    }
}

void mcp_http_free(McpClient* c) {
    McpHttp* h = c->http;
    if (!h) return;
    if (WaitForSingleObject(h->idle, 0) != WAIT_OBJECT_0) return;   // handlers still running: leak, don't crash
    CloseHandle(h->idle);
    vec_free(&h->headers);
    free(h);
    c->http = nullptr;
}
