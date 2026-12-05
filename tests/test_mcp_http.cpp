// MCP client over streamable HTTP against an in-test HTTP/1.1 server on 127.0.0.1 that answers through the MCP
// server core: modern JSON and SSE responses with header checks (Mcp-Method / Mcp-Name / x-mcp-header), and a
// legacy server (discover → 400, initialize, Mcp-Session-Id, GET → 405, DELETE on close).
#include "mcp/client.h"
#include "zc/jsonrpc.h"
#include "zc/mcp_server.h"
#include "test.h"
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {

enum Mode { MODE_JSON, MODE_SSE, MODE_LEGACY };

void tool_echo(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    const u32 t = json_get(a, obj, "text");
    mcp_result_text(out, json_str(a, t), (u32)strlen(json_str(a, t)));
}

void tool_region(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    mcp_result_printf(out, "region=%s", json_str(a, json_get(a, obj, "region")));
}

const McpToolDef TOOLS[] = {
    { "echo", "Echoes", R"({"type":"object","properties":{"text":{"type":"string"}}})", tool_echo, MCP_TOOL_READONLY },
    { "region", "Header param",
      R"({"type":"object","properties":{"region":{"type":"string","x-mcp-header":"Region"},"q":{"type":"string"}}})", tool_region, 0 },
    { "bad", "Invalid annotation", R"({"type":"object","properties":{"n":{"type":"number","x-mcp-header":"N"}}})", tool_echo, 0 },
    { "nested_bad", "Annotation under items",
      R"({"type":"object","properties":{"l":{"type":"array","items":{"type":"string","x-mcp-header":"L"}}}})", tool_echo, 0 },
};
const McpServerCore CORE = { "http-test", "2.0", nullptr, TOOLS, (u32)ARRAY_COUNT(TOOLS), nullptr };

struct Server {
    SOCKET ls;
    u16 port;
    Mode mode;
    HANDLE accept_thread;
    CRITICAL_SECTION cs;
    HANDLE conns[256];
    u32 conn_count;
    McpServerSession session;
    // observations
    u32 posts, gets, deletes, bad_session, mismatches;
    char last_call_headers[2048];
    bool saw_session_on_delete;
};

struct Conn {
    Server* s;
    SOCKET sock;
};

bool send_all(SOCKET s, const char* p, u32 n) {
    while (n) {
        const int k = send(s, p, (int)n, 0);
        if (k <= 0) return false;
        p += k;
        n -= (u32)k;
    }
    return true;
}

void respond(SOCKET s, const char* status, const char* ctype, const char* extra, const char* body, u32 len) {
    char head[512];
    snprintf(head, sizeof(head), "HTTP/1.1 %s\r\n%s%s%sContent-Length: %u\r\nConnection: close\r\n%s\r\n", status,
             ctype ? "Content-Type: " : "", ctype ? ctype : "", ctype ? "\r\n" : "", len, extra ? extra : "");
    if (send_all(s, head, (u32)strlen(head)) && len) send_all(s, body, len);
}

// Header value (case-insensitive name) from the raw request head.
bool header(const char* head, const char* name, char* out, u32 cap) {
    const size_t n = strlen(name);
    for (const char* p = head; (p = strchr(p, '\n')) != nullptr;) {
        ++p;
        if (!_strnicmp(p, name, n) && p[n] == ':') {
            p += n + 1;
            while (*p == ' ') ++p;
            u32 i = 0;
            while (p[i] && p[i] != '\r' && p[i] != '\n' && i + 1 < cap) {
                out[i] = p[i];
                ++i;
            }
            out[i] = 0;
            return true;
        }
    }
    out[0] = 0;
    return false;
}

void serve(Server* s, SOCKET sock, const char* method, const char* head, const char* body, u32 blen) {
    char v[512];
    if (!strcmp(method, "GET")) {
        EnterCriticalSection(&s->cs);
        ++s->gets;
        LeaveCriticalSection(&s->cs);
        respond(sock, "405 Method Not Allowed", nullptr, nullptr, "", 0);
        return;
    }
    if (!strcmp(method, "DELETE")) {
        EnterCriticalSection(&s->cs);
        ++s->deletes;
        s->saw_session_on_delete = header(head, "Mcp-Session-Id", v, sizeof(v)) && !strcmp(v, "sess-123");
        LeaveCriticalSection(&s->cs);
        respond(sock, "200 OK", nullptr, nullptr, "", 0);
        return;
    }
    JsonDoc d = {};
    if (!json_parse(&d, body, blen)) {
        json_free(&d);
        respond(sock, "400 Bad Request", nullptr, nullptr, "", 0);
        return;
    }
    char m[128];
    strncpy_s(m, json_str(&d, json_get(&d, 0, "method")), _TRUNCATE);
    const bool is_note = json_get(&d, 0, "id") == JSON_NONE;
    EnterCriticalSection(&s->cs);
    ++s->posts;
    LeaveCriticalSection(&s->cs);
    if (s->mode == MODE_LEGACY) {
        if (!strcmp(m, "server/discover")) {
            json_free(&d);
            respond(sock, "400 Bad Request", "text/plain", nullptr, "Bad Request: no session", 23);
            return;
        }
        if (strcmp(m, "initialize") && !(header(head, "Mcp-Session-Id", v, sizeof(v)) && !strcmp(v, "sess-123"))) {
            EnterCriticalSection(&s->cs);
            ++s->bad_session;
            LeaveCriticalSection(&s->cs);
            json_free(&d);
            respond(sock, "400 Bad Request", nullptr, nullptr, "", 0);
            return;
        }
    } else {
        // Modern header checks: version, method, name.
        char hm[128], hn[256];
        const bool ok_ver = header(head, "MCP-Protocol-Version", v, sizeof(v)) && !strcmp(v, "2026-07-28");
        const bool ok_m = header(head, "Mcp-Method", hm, sizeof(hm)) && !strcmp(hm, m);
        bool ok_n = true;
        if (!strcmp(m, "tools/call")) {
            ok_n = header(head, "Mcp-Name", hn, sizeof(hn)) &&
                   !strcmp(hn, json_str(&d, json_get(&d, json_get(&d, 0, "params"), "name")));
            EnterCriticalSection(&s->cs);
            strncpy_s(s->last_call_headers, head, _TRUNCATE);
            LeaveCriticalSection(&s->cs);
        }
        if (!is_note && (!ok_ver || !ok_m || !ok_n)) {
            EnterCriticalSection(&s->cs);
            ++s->mismatches;
            LeaveCriticalSection(&s->cs);
            Vec<char> e = {};
            buf_printf(&e, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":-32020,\"message\":\"Header mismatch\"}}",
                       json_str(&d, json_get(&d, 0, "id")));
            json_free(&d);
            respond(sock, "400 Bad Request", "application/json", nullptr, e.data, e.count);
            vec_free(&e);
            return;
        }
    }
    json_free(&d);
    if (is_note) {
        respond(sock, "202 Accepted", nullptr, nullptr, "", 0);
        return;
    }
    Vec<char> reply = {};
    EnterCriticalSection(&s->cs);
    mcp_server_handle(&CORE, &s->session, body, blen, &reply);
    LeaveCriticalSection(&s->cs);
    while (reply.count && reply.data[reply.count - 1] == '\n') --reply.count;
    const char* extra = s->mode == MODE_LEGACY && !strcmp(m, "initialize") ? "Mcp-Session-Id: sess-123\r\n" : nullptr;
    if (s->mode == MODE_SSE) {
        const char* head_s = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n";
        Vec<char> ev = {};
        buf_printf(&ev, ": keep-alive\n\nevent: message\ndata: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\","
                        "\"params\":{\"progressToken\":1,\"progress\":1}}\n\nevent: message\ndata: ");
        buf_append(&ev, reply.data, reply.count);
        buf_append(&ev, "\n\n", 2);
        if (send_all(sock, head_s, (u32)strlen(head_s))) send_all(sock, ev.data, ev.count);
        vec_free(&ev);
    } else {
        respond(sock, "200 OK", "application/json", extra, reply.data, reply.count);
    }
    vec_free(&reply);
}

DWORD WINAPI conn_thread(void* p) {
    Conn c = *(Conn*)p;
    free(p);
    Vec<char> buf = {};
    char tmp[4096];
    u32 head_len = 0, clen = 0;
    for (;;) {
        const int k = recv(c.sock, tmp, sizeof(tmp), 0);
        if (k <= 0) break;
        buf_append(&buf, tmp, (u32)k);
        if (!head_len) {
            const char* e = strstr(buf.data, "\r\n\r\n");
            if (!e) continue;
            head_len = (u32)(e - buf.data) + 4;
            char cl[32];
            if (header(buf.data, "Content-Length", cl, sizeof(cl))) clen = (u32)atoi(cl);
        }
        if (buf.count >= head_len + clen) break;
    }
    if (head_len && buf.count >= head_len + clen) {
        char method[16] = "";
        sscanf_s(buf.data, "%15s", method, (unsigned)sizeof(method));
        buf.data[head_len - 2] = 0;     // head ends at the blank line
        char* body = (char*)malloc(clen + 1);
        memcpy(body, buf.data + head_len, clen);
        body[clen] = 0;
        serve(c.s, c.sock, method, buf.data, body, clen);
        free(body);
    }
    vec_free(&buf);
    shutdown(c.sock, SD_SEND);
    DWORD to = 2000;
    setsockopt(c.sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    while (recv(c.sock, tmp, sizeof(tmp), 0) > 0) {}
    closesocket(c.sock);
    return 0;
}

DWORD WINAPI accept_thread(void* p) {
    Server* s = (Server*)p;
    for (;;) {
        SOCKET a = accept(s->ls, nullptr, nullptr);
        if (a == INVALID_SOCKET) return 0;
        Conn* c = (Conn*)malloc(sizeof(Conn));
        c->s = s;
        c->sock = a;
        EnterCriticalSection(&s->cs);
        HANDLE t = s->conn_count < 256 ? CreateThread(nullptr, 0, conn_thread, c, 0, nullptr) : nullptr;
        if (t) s->conns[s->conn_count++] = t;
        LeaveCriticalSection(&s->cs);
        if (!t) {
            free(c);
            closesocket(a);
        }
    }
}

Server* server_start(Mode mode) {
    WSADATA wd;
    WSAStartup(MAKEWORD(2, 2), &wd);
    Server* s = (Server*)calloc(1, sizeof(Server));
    s->mode = mode;
    InitializeCriticalSection(&s->cs);
    s->ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int alen = sizeof(a);
    bind(s->ls, (sockaddr*)&a, sizeof(a));
    listen(s->ls, 64);
    getsockname(s->ls, (sockaddr*)&a, &alen);
    s->port = ntohs(a.sin_port);
    s->accept_thread = CreateThread(nullptr, 0, accept_thread, s, 0, nullptr);
    return s;
}

void server_stop(Server* s) {
    closesocket(s->ls);
    WaitForSingleObject(s->accept_thread, INFINITE);
    CloseHandle(s->accept_thread);
    for (u32 i = 0; i < s->conn_count; ++i) {
        WaitForSingleObject(s->conns[i], 10000);
        CloseHandle(s->conns[i]);
    }
    DeleteCriticalSection(&s->cs);
    free(s);
    WSACleanup();
}

McpClient* connect(Server* s, char* err, u32 cap) {
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/mcp", s->port);
    McpClientOpts o = {};
    o.url = url;
    o.headers = "X-Test-Auth: token-1";
    o.start_timeout_ms = 10000;
    o.request_timeout_ms = 10000;
    return mcp_client_start(&o, err, cap);
}

}  // namespace

TEST(test_mcp_http_modern, "mcp: streamable HTTP modern (JSON and SSE responses, request headers, x-mcp-header)") {
    const Mode modes[] = { MODE_JSON, MODE_SSE };
    for (Mode mode : modes) {
        Server* s = server_start(mode);
        char err[512];
        McpClient* c = connect(s, err, sizeof(err));
        CHECKF(c != nullptr, "start (%d): %s", (int)mode, err);
        if (c) {
            McpClientInfo info;
            mcp_client_info(c, &info);
            CHECK(info.era == MCP_ERA_MODERN && !strcmp(info.server_name, "http-test") && !strcmp(info.server_version, "2.0"));
            McpToolList l;
            CHECK(mcp_client_list_tools(c, &l, err, sizeof(err)));
            // "bad" (header on a number) and "nested_bad" (header under items) are excluded.
            CHECKF(l.tools.count == 2, "tools %u", l.tools.count);
            mcp_tool_list_free(&l);
            McpToolResult r = {};
            McpCallOpts o = { 10000, nullptr };
            CHECK(mcp_client_call(c, "echo", "{\"text\":\"over http\"}", 20, &o, &r) && !strcmp(r.text.data, "over http"));
            mcp_result_free(&r);
            const char* args = "{\"region\":\"us-west1\",\"q\":\"x\"}";
            CHECK(mcp_client_call(c, "region", args, (u32)strlen(args), &o, &r) && !strcmp(r.text.data, "region=us-west1"));
            mcp_result_free(&r);
            CHECKF(strstr(s->last_call_headers, "Mcp-Param-Region: us-west1") && strstr(s->last_call_headers, "Mcp-Name: region") &&
                       strstr(s->last_call_headers, "X-Test-Auth: token-1"), "%s", s->last_call_headers);
            const char* uni = "{\"region\":\"\xE4\xB8\x96\xE7\x95\x8C\"}";
            CHECK(mcp_client_call(c, "region", uni, (u32)strlen(uni), &o, &r));
            mcp_result_free(&r);
            CHECKF(strstr(s->last_call_headers, "Mcp-Param-Region: =?base64?5LiW55WM?="), "%s", s->last_call_headers);
            CHECK(s->mismatches == 0);
            CHECK(mcp_client_ping(c, 5000));
            mcp_client_close(c);
        }
        CHECK(s->deletes == 0 && s->gets == 0);
        server_stop(s);
    }
}

TEST(test_mcp_http_legacy, "mcp: streamable HTTP legacy (fallback, Mcp-Session-Id, GET 405, DELETE)") {
    Server* s = server_start(MODE_LEGACY);
    char err[512];
    McpClient* c = connect(s, err, sizeof(err));
    CHECKF(c != nullptr, "start: %s", err);
    if (c) {
        McpClientInfo info;
        mcp_client_info(c, &info);
        CHECK(info.era == MCP_ERA_LEGACY && !strcmp(info.version, "2025-11-25"));
        McpToolList l;
        CHECK(mcp_client_list_tools(c, &l, err, sizeof(err)) && l.tools.count == 4);    // no x-mcp-header checks on legacy
        mcp_tool_list_free(&l);
        McpToolResult r = {};
        McpCallOpts o = { 10000, nullptr };
        CHECK(mcp_client_call(c, "echo", "{\"text\":\"legacy\"}", 17, &o, &r) && !strcmp(r.text.data, "legacy"));
        mcp_result_free(&r);
        CHECK(s->bad_session == 0);
        mcp_client_close(c);
    }
    CHECK(s->gets >= 1);    // the optional GET stream was tried (405)
    CHECK(s->deletes == 1 && s->saw_session_on_delete);
    server_stop(s);
    // Nothing listening: fails with a message.
    McpClientOpts o = {};
    o.url = "http://127.0.0.1:1/mcp";
    o.start_timeout_ms = 5000;
    CHECK(mcp_client_start(&o, err, sizeof(err)) == nullptr && err[0]);
    o.url = "ftp://x";
    CHECK(mcp_client_start(&o, err, sizeof(err)) == nullptr && strstr(err, "http"));
}
