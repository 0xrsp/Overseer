// Network security checks: credential headers across redirects, secret redaction in error text, plain-http base URLs.
// The redirect tests run two tiny 127.0.0.1 servers on different ports (= different sites).
#include "core/str.h"
#include "net/http.h"
#include "net/url.h"
#include "test.h"
#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <string.h>

TEST(test_sec_net_cred_headers, "sec: credential header names") {
    const char* yes[] = { "Authorization", "authorization", "Proxy-Authorization", "Cookie", "x-api-key", "x-goog-api-key",
                          "api-key", "X-Auth-Token", "Mcp-Session-Id", "X-Client-Secret", "X-Password" };
    for (const char* n : yes) CHECKF(http_header_is_credential(n, (u32)strlen(n)), "%s", n);
    const char* no[] = { "Accept", "Content-Type", "anthropic-version", "MCP-Protocol-Version", "Mcp-Method", "User-Agent" };
    for (const char* n : no) CHECKF(!http_header_is_credential(n, (u32)strlen(n)), "%s", n);
    CHECK(!http_header_is_credential("Cookies-Not", 3));        // length bounds the name ("Coo")
}

TEST(test_sec_net_redact, "sec: secrets redacted from error text") {
    const char* hdr = "Authorization: Bearer sk-proj-ABCDEFGH12345\r\nx-api-key:  sk-ant-api03-XYZ \r\nX-Short: abc\r\n"
                      "Content-Type: application/json\r\n";
    char t[256];
    str_copy(t, sizeof(t), "Invalid key sk-proj-ABCDEFGH12345 (sk-proj-ABCDEFGH12345); also sk-ant-api03-XYZ.");
    http_redact_secrets(t, hdr);
    CHECKF(!strcmp(t, "Invalid key *** (***); also ***."), "%s", t);
    str_copy(t, sizeof(t), "application/json abc");     // non-credential and short values stay
    http_redact_secrets(t, hdr);
    CHECK(!strcmp(t, "application/json abc"));
    http_redact_secrets(t, nullptr);
    http_redact_secrets(nullptr, hdr);
    str_copy(t, sizeof(t), "x-goog: AIzaSyQQQQQQQQ");
    http_redact_secrets(t, "x-goog-api-key: AIzaSyQQQQQQQQ");     // last line without CRLF
    CHECKF(!strcmp(t, "x-goog: ***"), "%s", t);
}

TEST(test_sec_net_plain_http, "sec: plain http to remote hosts") {
    CHECK(url_plain_http_remote("http://example.com"));
    CHECK(url_plain_http_remote("HTTP://192.168.1.5:8000/v1"));
    CHECK(url_plain_http_remote("http://127.example.com"));
    CHECK(url_plain_http_remote("http://localhost@evil.com"));
    CHECK(url_plain_http_remote("http://127.0.0.1@evil.com/"));
    CHECK(url_plain_http_remote("http://[fe80::1]:80"));
    CHECK(!url_plain_http_remote("https://example.com"));
    CHECK(!url_plain_http_remote("http://localhost:11434"));
    CHECK(!url_plain_http_remote("http://LOCALHOST"));
    CHECK(!url_plain_http_remote("http://127.0.0.1:1234/v1"));
    CHECK(!url_plain_http_remote("http://[::1]:8080"));
    CHECK(!url_plain_http_remote(""));
    CHECK(!url_plain_http_remote(nullptr));
}

// ---- redirects ----

namespace {

struct RdServer {
    SOCKET ls;
    u16 port;
    u16 other_port;             // where /go-cross points
    HANDLE thread;
    CRITICAL_SECTION cs;
    char land_head[4096];       // request head of the last /land
    u32 lands;
};

bool rd_send(SOCKET s, const char* p) {
    for (u32 n = (u32)strlen(p); n;) {
        const int k = send(s, p, (int)n, 0);
        if (k <= 0) return false;
        p += k;
        n -= (u32)k;
    }
    return true;
}

void rd_serve(RdServer* srv, SOCKET s) {
    char head[4096];
    u32 n = 0;
    while (n + 1 < sizeof(head)) {
        const int k = recv(s, head + n, (int)(sizeof(head) - 1 - n), 0);
        if (k <= 0) return;
        n += (u32)k;
        head[n] = 0;
        if (strstr(head, "\r\n\r\n")) break;
    }
    char target[256] = "";
    sscanf(head, "%*15s %255s", target);
    char resp[512];
    if (!strcmp(target, "/go-cross") || !strcmp(target, "/go-same")) {
        const u16 to = !strcmp(target, "/go-cross") ? srv->other_port : srv->port;
        snprintf(resp, sizeof(resp),
                 "HTTP/1.1 307 Temporary Redirect\r\nLocation: http://127.0.0.1:%u/land\r\nContent-Length: 0\r\n"
                 "Connection: close\r\n\r\n", to);
    } else if (!strcmp(target, "/land")) {
        EnterCriticalSection(&srv->cs);
        str_copy(srv->land_head, sizeof(srv->land_head), head);
        ++srv->lands;
        LeaveCriticalSection(&srv->cs);
        str_copy(resp, sizeof(resp), "HTTP/1.1 200 OK\r\nContent-Length: 6\r\nConnection: close\r\n\r\nlanded");
    } else {
        str_copy(resp, sizeof(resp), "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }
    rd_send(s, resp);
}

DWORD WINAPI rd_thread(void* p) {
    RdServer* srv = (RdServer*)p;
    for (;;) {
        SOCKET s = accept(srv->ls, nullptr, nullptr);
        if (s == INVALID_SOCKET) return 0;      // listening socket closed: stop
        DWORD to = 3000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
        rd_serve(srv, s);
        shutdown(s, SD_SEND);
        char tmp[256];
        while (recv(s, tmp, sizeof(tmp), 0) > 0) {}
        closesocket(s);
    }
}

bool rd_start(RdServer* srv) {
    *srv = {};
    InitializeCriticalSection(&srv->cs);
    srv->ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int alen = sizeof(a);
    if (srv->ls == INVALID_SOCKET || bind(srv->ls, (sockaddr*)&a, sizeof(a)) != 0 || listen(srv->ls, 16) != 0 ||
        getsockname(srv->ls, (sockaddr*)&a, &alen) != 0)
        return false;
    srv->port = ntohs(a.sin_port);
    srv->thread = CreateThread(nullptr, 0, rd_thread, srv, 0, nullptr);
    return srv->thread != nullptr;
}

void rd_stop(RdServer* srv) {
    if (srv->ls != INVALID_SOCKET && srv->ls) closesocket(srv->ls);
    if (srv->thread) {
        WaitForSingleObject(srv->thread, 10000);
        CloseHandle(srv->thread);
    }
    DeleteCriticalSection(&srv->cs);
}

bool rd_get(const RdServer* srv, const char* path, const char* headers, Vec<char>* body, HttpResult* res) {
    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u%s", srv->port, path);
    HttpRequest req = {};
    req.url = url;
    req.headers = headers;
    req.connect_timeout_ms = 5000;
    req.idle_timeout_ms = 5000;
    body->count = 0;
    return http_request_sync(&req, body, res);
}

}  // namespace

TEST(test_sec_net_redirect, "sec: credentials never follow a redirect to another site") {
    WSADATA wd;
    CHECK(WSAStartup(MAKEWORD(2, 2), &wd) == 0);
    RdServer a, b;
    const bool up_a = rd_start(&a), up_b = rd_start(&b);
    const bool up = up_a && up_b;
    CHECK(up);
    if (up) {
        a.other_port = b.port;
        Vec<char> body = {};
        HttpResult res = {};
        const char* creds = "Accept: application/json\r\nx-api-key: sk-test-SECRET-123456\r\nAuthorization: Bearer tok-SECRET-abcdef\r\n";

        // Another site: the credential headers are dropped and the call fails.
        rd_get(&a, "/go-cross", creds, &body, &res);
        CHECKF(res.win32_error == ERROR_WINHTTP_REDIRECT_FAILED, "error %u: %s", res.win32_error, res.error);
        CHECK(res.status == 0 && strstr(res.error, "another site"));
        EnterCriticalSection(&b.cs);
        CHECKF(!strstr(b.land_head, "SECRET"), "leaked: %s", b.land_head);
        LeaveCriticalSection(&b.cs);

        // The same site: followed with the headers.
        CHECK(rd_get(&a, "/go-same", creds, &body, &res));
        CHECKF(res.status == 200 && body.count == 6 && !memcmp(body.data, "landed", 6), "status %u", res.status);
        EnterCriticalSection(&a.cs);
        CHECK(a.lands == 1 && strstr(a.land_head, "sk-test-SECRET-123456") && strstr(a.land_head, "tok-SECRET-abcdef"));
        LeaveCriticalSection(&a.cs);

        // Another site without credentials (web fetch): followed as before.
        const u32 b_lands = b.lands;
        CHECK(rd_get(&a, "/go-cross", "Accept: text/html\r\n", &body, &res));
        CHECKF(res.status == 200 && body.count == 6, "status %u error %s", res.status, res.error);
        CHECK(b.lands == b_lands + 1);
        vec_free(&body);
    }
    rd_stop(&a);
    rd_stop(&b);
    WSACleanup();
}
