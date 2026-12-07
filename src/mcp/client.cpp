// MCP client protocol: era detection, handshake, tools/list, tools/call, server-initiated messages (see client.h).
#include "mcp/client_internal.h"
#include "text/json2toon.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

const char* const MCP_VERSION_MODERN = "2026-07-28";
const char* const MCP_VERSIONS_LEGACY[] = { "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05" };
const u32 MCP_VERSIONS_LEGACY_COUNT = (u32)ARRAY_COUNT(MCP_VERSIONS_LEGACY);
const char* const MCP_CLIENT_NAME = "multi-acc-ade";
const char* const MCP_CLIENT_VERSION = "0.1.0";

namespace {
constexpr u32 MAX_TOOLS = 2000;
constexpr u32 MAX_PAGES = 100;
constexpr u32 MAX_SCHEMA = 256 * 1024;
constexpr u32 MAX_DESCRIPTION = 16 * 1024;
// Modern JSON-RPC errors: HeaderMismatch, MissingRequiredClientCapability, UnsupportedProtocolVersion.
constexpr i64 ERR_HEADER_MISMATCH = -32020;
constexpr i64 ERR_UNSUPPORTED_VERSION = -32022;
}  // namespace

static bool legacy_version_known(const char* v) {
    for (u32 i = 0; i < MCP_VERSIONS_LEGACY_COUNT; ++i)
        if (!strcmp(v, MCP_VERSIONS_LEGACY[i])) return true;
    return false;
}

void mcp_tool_list_free(McpToolList* l) {
    for (u32 i = 0; i < l->tools.count; ++i) {
        vec_free(&l->tools.data[i].description);
        vec_free(&l->tools.data[i].schema);
    }
    vec_free(&l->tools);
}

// ---- requests ----

void mcp_write_meta(McpClient* c, JsonWriter* w) {
    if (c->era == MCP_ERA_LEGACY) return;
    jw_key(w, "_meta");
    jw_obj_begin(w);
    jw_key(w, "io.modelcontextprotocol/protocolVersion");
    jw_str(w, MCP_VERSION_MODERN);
    jw_key(w, "io.modelcontextprotocol/clientInfo");
    jw_obj_begin(w);
    jw_key(w, "name");
    jw_str(w, MCP_CLIENT_NAME);
    jw_key(w, "version");
    jw_str(w, MCP_CLIENT_VERSION);
    jw_obj_end(w);
    jw_key(w, "io.modelcontextprotocol/clientCapabilities");
    jw_obj_begin(w);
    jw_obj_end(w);
    jw_obj_end(w);
}

// Sends `method` with params {_meta (modern), <extra members>} and waits. `extra` is a list of members without braces.
static bool call(McpClient* c, const char* method, const char* extra, u32 timeout, const volatile bool* cancel, JrpcReply* r) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    mcp_write_meta(c, &w);
    if (extra && *extra) {
        if (p.count > 1) buf_append(&p, ",", 1);
        buf_append(&p, extra, (u32)strlen(extra));
    }
    buf_append(&p, "}", 1);
    const bool ok = jrpc_call(c->conn, method, p.data, p.count, timeout, cancel, r);
    vec_free(&p);
    return ok;
}

static void reply_error(const JrpcReply* r, const char* what, char* err, u32 cap) {
    if (r->status == JRPC_ERROR) snprintf(err, cap, "%s: error %lld: %s", what, (long long)r->code, r->message);
    else snprintf(err, cap, "%s: %s", what, r->message);
}

// "complete" or absent (earlier servers) is a final result.
static bool result_complete(const JrpcReply* r) {
    const u32 t = json_get(&r->doc, r->result, "resultType");
    return t == JSON_NONE || !strcmp(json_str(&r->doc, t), "complete");
}

static void read_server_info(McpClient* c, const JsonDoc* d, u32 info) {
    AcquireSRWLockExclusive((SRWLOCK*)&c->lock);
    if (json_kind(d, json_get(d, info, "name")) == JSON_STRING)
        strncpy_s(c->server_name, json_str(d, json_get(d, info, "name")), _TRUNCATE);
    if (json_kind(d, json_get(d, info, "version")) == JSON_STRING)
        strncpy_s(c->server_version, json_str(d, json_get(d, info, "version")), _TRUNCATE);
    ReleaseSRWLockExclusive((SRWLOCK*)&c->lock);
}

static void read_capabilities(McpClient* c, const JsonDoc* d, u32 caps) {
    bool lc = false;
    json_bool(d, json_get(d, json_get(d, caps, "tools"), "listChanged"), &lc);
    c->tools_list_changed = lc;
}

// ---- server → client messages ----

static void file_uri(const char* path, Vec<char>* out) {
    buf_append(out, "file:///", 8);
    for (const u8* p = (const u8*)path; *p; ++p) {
        const u8 ch = *p == '\\' ? '/' : *p;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("/-._~:", ch))
            buf_append(out, (const char*)&ch, 1);
        else buf_printf(out, "%%%02X", ch);
    }
}

void mcp_client_on_request(void* user, JrpcConn* conn, const JrpcId* id, const char* method, const JsonDoc*, u32) {
    McpClient* c = (McpClient*)user;
    if (!strcmp(method, "ping")) {
        jrpc_respond(conn, id, "{}", 2);
    } else if (!strcmp(method, "roots/list") && c->root_count) {
        Vec<char> o = {};
        JsonWriter w;
        jw_init(&w, &o);
        jw_obj_begin(&w);
        jw_key(&w, "roots");
        jw_arr_begin(&w);
        for (u32 i = 0; i < c->root_count; ++i) {
            Vec<char> uri = {};
            file_uri(c->roots[i], &uri);
            jw_obj_begin(&w);
            jw_key(&w, "uri");
            jw_str_n(&w, uri.data, uri.count);
            jw_key(&w, "name");
            const char* base = strrchr(c->roots[i], '\\');
            jw_str(&w, base && base[1] ? base + 1 : c->roots[i]);
            jw_obj_end(&w);
            vec_free(&uri);
        }
        jw_arr_end(&w);
        jw_obj_end(&w);
        jrpc_respond(conn, id, o.data, o.count);
        vec_free(&o);
    } else {
        char msg[160];
        snprintf(msg, sizeof(msg), "Method not found: %.100s", method);
        jrpc_respond_error(conn, id, JRPC_METHOD_NOT_FOUND, msg);
    }
}

void mcp_client_on_notification(void* user, const char* method, const JsonDoc*, u32) {
    McpClient* c = (McpClient*)user;
    if (!strcmp(method, "notifications/tools/list_changed") && c->ev.on_tools_changed && !c->closing)
        c->ev.on_tools_changed(c->ev.user);
    // progress, logging, resource updates, subscription acknowledgements: not used.
}

void mcp_client_on_transport_closed(McpClient* c, const char* why) {
    jrpc_close(c->conn, why);
    if (!c->closing && c->ev.on_closed) c->ev.on_closed(c->ev.user, why);
}

// ---- modern list-change subscription ----

static void open_listen(McpClient* c);

static void listen_done(void* user, JrpcReply* r) {
    McpClient* c = (McpClient*)user;
    // Stdio subscriptions end with the process; an HTTP stream may drop: reopen a few times.
    const bool reopen = !c->closing && c->transport == MCP_HTTP && r->status != JRPC_CLOSED && r->status != JRPC_CANCELLED &&
                        r->status != JRPC_ERROR && ++c->listen_failures <= 5;
    if (reopen && c->listen_timer) {
        FILETIME ft;
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(2000 * 10000);
        ft.dwLowDateTime = due.LowPart;
        ft.dwHighDateTime = (DWORD)due.HighPart;
        SetThreadpoolTimer((PTP_TIMER)c->listen_timer, &ft, 0, 100);
    }
    mcp_client_release(c);
}

static void CALLBACK listen_timer_cb(PTP_CALLBACK_INSTANCE, void* ctx, PTP_TIMER) {
    open_listen((McpClient*)ctx);
}

static void open_listen(McpClient* c) {
    if (c->closing) return;
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    mcp_write_meta(c, &w);
    jw_key(&w, "notifications");
    jw_obj_begin(&w);
    jw_key(&w, "toolsListChanged");
    jw_bool(&w, true);
    jw_obj_end(&w);
    jw_obj_end(&w);
    mcp_client_addref(c);   // held by the pending request (released in listen_done)
    c->listen_id = jrpc_request(c->conn, "subscriptions/listen", p.data, p.count, 0, listen_done, c);
    vec_free(&p);
}

// ---- handshake ----

namespace {
struct Probe {
    HANDLE ev;
    JrpcReply reply;
};
}  // namespace

static void probe_done(void* user, JrpcReply* r) {
    Probe* p = (Probe*)user;
    p->reply = *r;
    r->doc = {};
    SetEvent(p->ev);
}

// Modern result of server/discover / the modern error codes. 1 = modern, 0 = not modern, -1 = modern but no common
// version (message in err); `legacy_ok` set when the server also lists a legacy version we speak.
static int classify_probe(McpClient* c, const JrpcReply* r, bool* legacy_ok, char* err, u32 cap) {
    *legacy_ok = false;
    const JsonDoc* d = &r->doc;
    if (r->status == JRPC_OK) {
        const u32 sv = json_get(d, r->result, "supportedVersions");
        if (json_kind(d, sv) != JSON_ARRAY) return 0;
        bool modern = false;
        for (u32 v = d->nodes.data[sv].first; v != JSON_NONE; v = d->nodes.data[v].next) {
            modern = modern || !strcmp(json_str(d, v), MCP_VERSION_MODERN);
            *legacy_ok = *legacy_ok || legacy_version_known(json_str(d, v));
        }
        if (!modern) {
            snprintf(err, cap, "the server doesn't support MCP %s", MCP_VERSION_MODERN);
            return -1;
        }
        read_capabilities(c, d, json_get(d, r->result, "capabilities"));
        read_server_info(c, d, json_get(d, json_get(d, r->result, "_meta"), "io.modelcontextprotocol/serverInfo"));
        return 1;
    }
    if (r->status != JRPC_ERROR || r->code > ERR_HEADER_MISMATCH || r->code < ERR_UNSUPPORTED_VERSION) return 0;
    if (r->code == ERR_UNSUPPORTED_VERSION) {
        const u32 sup = json_get(d, r->error_data, "supported");
        char list[256] = "";
        for (u32 v = json_kind(d, sup) == JSON_ARRAY ? d->nodes.data[sup].first : JSON_NONE; v != JSON_NONE; v = d->nodes.data[v].next) {
            *legacy_ok = *legacy_ok || legacy_version_known(json_str(d, v));
            if (list[0]) strncat_s(list, ", ", _TRUNCATE);
            strncat_s(list, json_str(d, v), _TRUNCATE);
        }
        snprintf(err, cap, "the server speaks MCP %s only", list[0] ? list : "(no versions listed)");
    } else {
        reply_error(r, "server/discover", err, cap);
    }
    return -1;
}

static bool legacy_init(McpClient* c, u32 timeout, const volatile bool* cancel, char* err, u32 cap) {
    c->era = MCP_ERA_LEGACY;
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "protocolVersion");
    jw_str(&w, MCP_VERSIONS_LEGACY[0]);
    jw_key(&w, "capabilities");
    jw_obj_begin(&w);
    if (c->root_count) {
        jw_key(&w, "roots");
        jw_obj_begin(&w);
        jw_key(&w, "listChanged");
        jw_bool(&w, false);
        jw_obj_end(&w);
    }
    jw_obj_end(&w);
    jw_key(&w, "clientInfo");
    jw_obj_begin(&w);
    jw_key(&w, "name");
    jw_str(&w, MCP_CLIENT_NAME);
    jw_key(&w, "version");
    jw_str(&w, MCP_CLIENT_VERSION);
    jw_obj_end(&w);
    jw_obj_end(&w);
    JrpcReply r;
    const bool ok = jrpc_call(c->conn, "initialize", p.data, p.count, timeout, cancel, &r);
    vec_free(&p);
    bool good = false;
    if (!ok) {
        reply_error(&r, "initialize", err, cap);
    } else {
        const char* v = json_str(&r.doc, json_get(&r.doc, r.result, "protocolVersion"));
        if (!legacy_version_known(v)) {
            snprintf(err, cap, "the server answered initialize with unsupported protocol version \"%.40s\"", v);
        } else {
            strncpy_s(c->version, v, _TRUNCATE);
            read_capabilities(c, &r.doc, json_get(&r.doc, r.result, "capabilities"));
            read_server_info(c, &r.doc, json_get(&r.doc, r.result, "serverInfo"));
            good = jrpc_notify(c->conn, "notifications/initialized", nullptr, 0);
            if (!good) snprintf(err, cap, "the server went away during the handshake");
        }
    }
    jrpc_reply_free(&r);
    if (good && c->transport == MCP_HTTP) mcp_http_open_get(c);
    return good;
}

// Waits for the event in slices so `cancel` is honored. True when signaled.
static bool wait_ev(HANDLE ev, u32 ms, const volatile bool* cancel) {
    const u64 end = GetTickCount64() + ms;
    for (;;) {
        const u64 now = GetTickCount64();
        const u32 slice = now >= end ? 0 : (end - now > 50 ? 50 : (u32)(end - now));
        if (WaitForSingleObject(ev, slice) == WAIT_OBJECT_0) return true;
        if (now >= end || (cancel && *cancel)) return false;
    }
}

static bool handshake(McpClient* c, u32 start_timeout, u32 probe_timeout, const volatile bool* cancel, char* err, u32 cap) {
    const u64 t0 = GetTickCount64();
    Probe pr = {};
    pr.ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!pr.ev) {
        snprintf(err, cap, "out of resources");
        return false;
    }
    char perr[300] = "";
    c->era = MCP_ERA_UNKNOWN;
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    mcp_write_meta(c, &w);
    jw_obj_end(&w);
    // stdio: unanswered for probe_timeout = legacy; HTTP always answers (status codes).
    const u64 probe_id = jrpc_request(c->conn, "server/discover", p.data, p.count, start_timeout, probe_done, &pr);
    vec_free(&p);
    const u32 wait = c->transport == MCP_STDIO ? probe_timeout : start_timeout;
    bool answered = wait_ev(pr.ev, wait, cancel);
    bool ok = false;
    bool legacy_ok = false;
    int kind = answered ? classify_probe(c, &pr.reply, &legacy_ok, perr, sizeof(perr)) : 0;
    if (cancel && *cancel) {
        snprintf(err, cap, "cancelled");
    } else if (answered && pr.reply.status == JRPC_CLOSED) {
        snprintf(err, cap, "%s", pr.reply.message);
    } else if (kind == 1) {
        c->era = MCP_ERA_MODERN;
        strncpy_s(c->version, MCP_VERSION_MODERN, _TRUNCATE);
        ok = true;
    } else if (kind == -1 && !legacy_ok) {
        snprintf(err, cap, "%s", perr);
    } else {
        const u64 used = GetTickCount64() - t0;
        const u32 left = used < start_timeout ? (u32)(start_timeout - used) : 1000;
        ok = legacy_init(c, left, cancel, err, cap);
        // A slow modern server may answer the probe after all (and reject initialize).
        if (!ok && !answered && !(cancel && *cancel) && WaitForSingleObject(pr.ev, 1000) == WAIT_OBJECT_0) {
            answered = true;
            c->era = MCP_ERA_UNKNOWN;
            if (classify_probe(c, &pr.reply, &legacy_ok, perr, sizeof(perr)) == 1) {
                c->era = MCP_ERA_MODERN;
                strncpy_s(c->version, MCP_VERSION_MODERN, _TRUNCATE);
                ok = true;
            } else {
                c->era = MCP_ERA_LEGACY;
            }
        }
    }
    if (!answered) {
        jrpc_cancel(c->conn, probe_id);             // a legacy server that ignored the probe
        WaitForSingleObject(pr.ev, INFINITE);       // probe_done has run (or runs now) before `pr` leaves scope
    }
    jrpc_reply_free(&pr.reply);
    CloseHandle(pr.ev);
    if (ok && c->era == MCP_ERA_MODERN && c->tools_list_changed) open_listen(c);
    return ok;
}

// ---- lifetime ----

McpClient* mcp_client_start(const McpClientOpts* o, char* err, u32 cap) {
    err[0] = 0;
    const bool http = o->url && *o->url;
    if (!http && !(o->cmdline && *o->cmdline)) {
        snprintf(err, cap, "the MCP server has neither a command nor a url");
        return nullptr;
    }
    McpClient* c = (McpClient*)calloc(1, sizeof(McpClient));
    if (!c) {
        snprintf(err, cap, "out of memory");
        return nullptr;
    }
    c->refs = 1;
    c->transport = http ? MCP_HTTP : MCP_STDIO;
    c->ev = o->events;
    c->request_timeout = o->request_timeout_ms ? o->request_timeout_ms : 60000;
    c->listen_timer = CreateThreadpoolTimer(listen_timer_cb, c, nullptr);
    if (o->root_count && o->roots) {
        c->roots = (char**)calloc(o->root_count, sizeof(char*));
        for (u32 i = 0; c->roots && i < o->root_count; ++i)
            if (o->roots[i]) c->roots[c->root_count++] = _strdup(o->roots[i]);
    }
    const u32 start_timeout = o->start_timeout_ms ? o->start_timeout_ms : 60000;
    const u32 probe_timeout = o->probe_timeout_ms ? o->probe_timeout_ms : 5000;
    const bool started = http ? mcp_http_start(c, o, err, cap) : mcp_stdio_start(c, o, err, cap);
    if (!started || !handshake(c, start_timeout, probe_timeout, o->cancel, err, cap)) {
        if (!err[0]) snprintf(err, cap, "the MCP handshake failed");
        if (c->transport == MCP_STDIO && c->log.buf) {     // the server's last words help more than ours
            Vec<char> log = {};
            log_ring_copy(&c->log, &log);
            u32 n = log.count;
            while (n && (log.data[n - 1] == '\n' || log.data[n - 1] == '\r')) --n;
            u32 s = n;
            while (s && log.data[s - 1] != '\n' && n - s < 200) --s;
            if (n > s) {
                const u32 used = (u32)strlen(err);
                snprintf(err + used, cap - used, " (stderr: %.*s)", (int)(n - s), log.data + s);
            }
            vec_free(&log);
        }
        mcp_client_close(c);
        return nullptr;
    }
    return c;
}

void mcp_client_close(McpClient* c) {
    if (!c) return;
    if (InterlockedExchange(&c->closing, 1) == 0) {
        if (c->listen_timer) {
            SetThreadpoolTimer((PTP_TIMER)c->listen_timer, nullptr, 0, 0);
            WaitForThreadpoolTimerCallbacks((PTP_TIMER)c->listen_timer, TRUE);
        }
        if (c->transport == MCP_STDIO) mcp_stdio_shutdown(c);
        else mcp_http_shutdown(c);
    }
    mcp_client_release(c);
}

static DWORD WINAPI close_thread(void* c) {
    mcp_client_close((McpClient*)c);
    return 0;
}

void mcp_clients_close(McpClient* const* list, u32 n) {
    HANDLE threads[MAXIMUM_WAIT_OBJECTS];
    u32 nt = 0;
    for (u32 i = 0; i < n; ++i) {
        if (!list[i]) continue;
        HANDLE t = nt < MAXIMUM_WAIT_OBJECTS
                       ? CreateThread(nullptr, 64 * 1024, close_thread, list[i], STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)
                       : nullptr;
        if (t) threads[nt++] = t;
        else mcp_client_close(list[i]);
    }
    if (nt) WaitForMultipleObjects(nt, threads, TRUE, INFINITE);
    for (u32 i = 0; i < nt; ++i) CloseHandle(threads[i]);
}

void mcp_client_addref(McpClient* c) {
    InterlockedIncrement(&c->refs);
}

void mcp_client_release(McpClient* c) {
    if (!c || InterlockedDecrement(&c->refs) != 0) return;
    if (c->transport == MCP_HTTP) {
        mcp_http_free(c);
        if (c->http) return;    // HTTP handlers never finished: leak rather than free memory they may touch
    }
    if (c->listen_timer) CloseThreadpoolTimer((PTP_TIMER)c->listen_timer);
    jrpc_free(c->conn);
    log_ring_free(&c->log);
    for (u32 i = 0; i < c->root_count; ++i) free(c->roots[i]);
    free(c->roots);
    vec_free(&c->hparams);
    free(c);
}

// ---- tools ----

static bool header_token(const char* s) {
    if (!*s || strlen(s) >= 64) return false;
    for (const char* p = s; *p; ++p)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("!#$%&'*+-.^_`|~", *p)))
            return false;
    return true;
}

static u32 count_key(const JsonDoc* d, u32 node, const char* key, u32 depth) {
    const JsonNode* n = json_node(d, node);
    if (!n || depth > 64 || (n->kind != JSON_OBJECT && n->kind != JSON_ARRAY)) return 0;
    u32 total = 0;
    for (u32 ch = n->first; ch != JSON_NONE; ch = d->nodes.data[ch].next) {
        if (n->kind == JSON_OBJECT && !strcmp(json_key(d, ch), key)) ++total;
        total += count_key(d, ch, key, depth + 1);
    }
    return total;
}

// x-mcp-header annotations reachable through "properties" chains only (streamable HTTP spec). False when the tool
// definition is invalid (annotation elsewhere, bad name, duplicate, non-primitive type).
static bool collect_headers(const JsonDoc* d, u32 schema, const char* tool, char* path, u32 path_len, u32 depth,
                            Vec<McpHeaderParam>* out, u32 first, u32* found) {
    const u32 props = json_get(d, schema, "properties");
    if (json_kind(d, props) != JSON_OBJECT || depth > 8) return true;
    for (u32 p = d->nodes.data[props].first; p != JSON_NONE; p = d->nodes.data[p].next) {
        const char* key = json_key(d, p);
        const u32 kl = (u32)strlen(key);
        if (path_len + kl + 2 >= 256) return false;
        char sub[256];
        memcpy(sub, path, path_len);
        u32 sl = path_len;
        if (sl) sub[sl++] = '\x1f';
        memcpy(sub + sl, key, kl);
        sl += kl;
        sub[sl] = 0;
        const u32 h = json_get(d, p, "x-mcp-header");
        if (h != JSON_NONE) {
            ++*found;
            const char* type = json_str(d, json_get(d, p, "type"));
            if (json_kind(d, h) != JSON_STRING || !header_token(json_str(d, h))) return false;
            if (strcmp(type, "string") && strcmp(type, "integer") && strcmp(type, "boolean")) return false;
            for (u32 i = first; i < out->count; ++i)
                if (!_stricmp(out->data[i].header, json_str(d, h))) return false;
            McpHeaderParam* hp = vec_push(out);
            if (!hp) return false;
            strncpy_s(hp->tool, tool, _TRUNCATE);
            strncpy_s(hp->path, sub, _TRUNCATE);
            strncpy_s(hp->header, json_str(d, h), _TRUNCATE);
        }
        if (!collect_headers(d, p, tool, sub, sl, depth + 1, out, first, found)) return false;
    }
    return true;
}

bool mcp_client_list_tools(McpClient* c, McpToolList* out, char* err, u32 cap) {
    *out = {};
    char cursor[1024] = "";
    Vec<McpHeaderParam> hp = {};
    bool ok = true;
    for (u32 page = 0; page < MAX_PAGES; ++page) {
        Vec<char> extra = {};
        if (cursor[0]) {
            JsonWriter w;
            jw_init(&w, &extra);
            jw_str(&w, "cursor");
            buf_append(&extra, ":", 1);
            jw_str(&w, cursor);
        }
        JrpcReply r;
        const bool got = call(c, "tools/list", extra.data, c->request_timeout, nullptr, &r);
        vec_free(&extra);
        if (!got || !result_complete(&r)) {
            if (got) snprintf(err, cap, "tools/list: unexpected result type");
            else reply_error(&r, "tools/list", err, cap);
            jrpc_reply_free(&r);
            ok = false;
            break;
        }
        const JsonDoc* d = &r.doc;
        const u32 tools = json_get(d, r.result, "tools");
        for (u32 t = json_kind(d, tools) == JSON_ARRAY ? d->nodes.data[tools].first : JSON_NONE; t != JSON_NONE;
             t = d->nodes.data[t].next) {
            const u32 name = json_get(d, t, "name");
            if (json_kind(d, name) != JSON_STRING || !d->nodes.data[name].len || d->nodes.data[name].len >= 128) continue;
            if (out->tools.count >= MAX_TOOLS) break;
            const u32 schema = json_get(d, t, "inputSchema");
            if (c->transport == MCP_HTTP && c->era == MCP_ERA_MODERN && json_kind(d, schema) == JSON_OBJECT) {
                const u32 first = hp.count;
                u32 found = 0;
                char path[256] = "";
                const bool valid = collect_headers(d, schema, json_str(d, name), path, 0, 0, &hp, first, &found) &&
                                   found == count_key(d, schema, "x-mcp-header", 0);
                if (!valid) {       // spec: exclude the tool (the rest stay usable)
                    hp.count = first;
                    continue;
                }
            }
            McpToolInfo* ti = vec_push(&out->tools);
            if (!ti) break;
            strncpy_s(ti->name, json_str(d, name), _TRUNCATE);
            const u32 title = json_get(d, t, "title");
            if (json_kind(d, title) == JSON_STRING) strncpy_s(ti->title, json_str(d, title), _TRUNCATE);
            const u32 notes = json_get(d, t, "annotations");
            ti->read_only = json_kind(d, notes) == JSON_OBJECT && json_kind(d, json_get(d, notes, "readOnlyHint")) == JSON_TRUE;
            const u32 desc = json_get(d, t, "description");
            const u32 dl = json_kind(d, desc) == JSON_STRING ? d->nodes.data[desc].len : 0;
            buf_append(&ti->description, dl ? json_str(d, desc) : "", dl < MAX_DESCRIPTION ? dl : MAX_DESCRIPTION);
            JsonWriter w;
            jw_init(&w, &ti->schema);
            if (json_kind(d, schema) == JSON_OBJECT) jrpc_write_value(&w, d, schema);
            if (!ti->schema.count || ti->schema.count > MAX_SCHEMA) {
                ti->schema.count = 0;
                buf_append(&ti->schema, "{\"type\":\"object\"}", 17);
            }
        }
        const u32 next = json_get(d, r.result, "nextCursor");
        const bool more = json_kind(d, next) == JSON_STRING && d->nodes.data[next].len && d->nodes.data[next].len < sizeof(cursor) &&
                          strcmp(cursor, json_str(d, next));
        if (more) strncpy_s(cursor, json_str(d, next), _TRUNCATE);
        jrpc_reply_free(&r);
        if (!more || out->tools.count >= MAX_TOOLS) break;
    }
    if (ok && c->transport == MCP_HTTP) {
        AcquireSRWLockExclusive((SRWLOCK*)&c->lock);
        vec_free(&c->hparams);
        c->hparams = hp;
        hp = {};
        ReleaseSRWLockExclusive((SRWLOCK*)&c->lock);
    }
    vec_free(&hp);
    if (!ok) mcp_tool_list_free(out);
    return ok;
}

bool mcp_client_call(McpClient* c, const char* tool, const char* args_json, u32 args_len, const McpCallOpts* o,
                     McpToolResult* out) {
    *out = {};
    Vec<char> extra = {};
    JsonWriter w;
    jw_init(&w, &extra);
    jw_str(&w, "name");
    buf_append(&extra, ":", 1);
    jw_str(&w, tool);
    buf_append(&extra, ",", 1);
    jw_str(&w, "arguments");
    buf_append(&extra, ":", 1);
    jw_init(&w, &extra);
    if (!args_len || !args_json) {
        buf_append(&extra, "{}", 2);
    } else if (!jrpc_write_json(&w, args_json, args_len, JSON_OBJECT)) {
        vec_free(&extra);
        mcp_result_error(out, "the tool arguments must be a JSON object");
        return false;
    }
    const u32 timeout = o && o->timeout_ms ? o->timeout_ms : 120000;
    JrpcReply r;
    const bool got = call(c, "tools/call", extra.data, timeout, o ? o->cancel : nullptr, &r);
    vec_free(&extra);
    bool ok = false;
    if (got && result_complete(&r)) {
        mcp_result_from_json(&r.doc, r.result, out);
        if (!out->is_error && out->text.count >= 256) {
            Vec<char> compact = {};
            if (json_to_toon_if_smaller(out->text.data, out->text.count, &compact)) {
                vec_free(&out->text);
                out->text = compact;
            }
        }
        ok = true;
    } else if (got) {
        mcp_result_error(out, "the MCP server asked for user input, which this client doesn't support");
    } else if (r.status == JRPC_TIMEOUT) {
        mcp_result_error(out, "the MCP tool call timed out after %u s", timeout / 1000);
    } else if (r.status == JRPC_CANCELLED) {
        mcp_result_error(out, "the MCP tool call was cancelled");
    } else if (r.status == JRPC_ERROR) {
        mcp_result_error(out, "MCP error %lld: %s", (long long)r.code, r.message);
    } else {
        mcp_result_error(out, "MCP server unavailable: %s", r.message);
    }
    jrpc_reply_free(&r);
    return ok;
}

bool mcp_client_ping(McpClient* c, u32 timeout_ms) {
    JrpcReply r;
    const bool ok = call(c, c->era == MCP_ERA_MODERN ? "server/discover" : "ping", nullptr, timeout_ms, nullptr, &r);
    jrpc_reply_free(&r);
    return ok;
}

void mcp_client_info(McpClient* c, McpClientInfo* out) {
    *out = {};
    AcquireSRWLockShared((SRWLOCK*)&c->lock);
    out->era = c->era;
    strncpy_s(out->version, c->version, _TRUNCATE);
    strncpy_s(out->server_name, c->server_name, _TRUNCATE);
    strncpy_s(out->server_version, c->server_version, _TRUNCATE);
    out->tools_list_changed = c->tools_list_changed;
    out->pid = c->proc.pid;
    ReleaseSRWLockShared((SRWLOCK*)&c->lock);
    out->alive = !c->closing && c->conn && !jrpc_closed(c->conn);
}

void mcp_client_stderr(McpClient* c, Vec<char>* out) {
    log_ring_copy(&c->log, out);
}
