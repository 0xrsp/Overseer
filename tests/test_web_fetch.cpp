// web_fetch tool against a tiny local HTTP server (127.0.0.1 only): HTML → markdown, JSON passthrough, binary
// refusal, size / char caps, scheme rules, cancel.
#include "agent/tool.h"
#include "test.h"
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {
struct FetchServer {
    SOCKET ls;
    u16 port;
    HANDLE thread, stop;
};

const char PAGE[] = "<html><head><title>Local page</title></head><body><nav>menu</nav><main><h1>Hello</h1>"
                    "<p>See <a href=\"/docs/a.html\">docs</a>.</p><pre><code class=\"language-js\">let x = 1;</code></pre>"
                    "</main></body></html>";
const char JSON_BODY[] = "{\"a\": [1, 2], \"s\": \"<b>not html</b>\"}";
const u8 PNG[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 1 };

void send_all(SOCKET s, const char* p, u32 n) {
    while (n) {
        const int k = send(s, p, (int)n, 0);
        if (k <= 0) return;
        p += k;
        n -= (u32)k;
    }
}

void respond(SOCKET s, const char* status, const char* ctype, const char* body, u32 len) {
    char head[512];
    snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Length: %u\r\nConnection: close\r\n%s%s%s\r\n", status, len,
             ctype ? "Content-Type: " : "", ctype ? ctype : "", ctype ? "\r\n" : "");
    send_all(s, head, (u32)strlen(head));
    send_all(s, body, len);
}

void serve(FetchServer* srv, SOCKET s) {
    char req[4096];
    u32 n = 0;
    while (n < sizeof(req) - 1) {
        const int k = recv(s, req + n, (int)(sizeof(req) - 1 - n), 0);
        if (k <= 0) break;
        n += (u32)k;
        req[n] = 0;
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[n] = 0;
    char target[256] = {};
    sscanf(req, "%*s %255s", target);
    if (!strcmp(target, "/page.html")) {
        respond(s, "200 OK", "text/html; charset=utf-8", PAGE, sizeof(PAGE) - 1);
    } else if (!strcmp(target, "/data.json")) {
        respond(s, "200 OK", "application/json", JSON_BODY, sizeof(JSON_BODY) - 1);
    } else if (!strcmp(target, "/big.json")) {
        Vec<char> j = {};
        buf_append(&j, "{\"rows\":[", 9);
        for (u32 i = 0; i < 10; ++i) {
            if (i) buf_append(&j, ",", 1);
            buf_printf(&j, "{\"id\":%u,\"name\":\"row_%u\",\"status\":\"ready\"}", i + 1, i + 1);
        }
        buf_append(&j, "]}", 2);
        respond(s, "200 OK", "application/json", j.data, j.count);
        vec_free(&j);
    } else if (!strcmp(target, "/items.ndjson")) {
        Vec<char> nd = {};
        for (u32 i = 0; i < 10; ++i)
            buf_printf(&nd, "{\"id\":%u,\"name\":\"item_%u\",\"status\":\"ok\"}\n", i + 1, i + 1);
        respond(s, "200 OK", "application/x-ndjson", nd.data, nd.count);
        vec_free(&nd);
    } else if (!strcmp(target, "/latin1.txt")) {
        respond(s, "200 OK", "text/plain; charset=ISO-8859-1", "caf\xE9", 4);
    } else if (!strcmp(target, "/image.png")) {
        respond(s, "200 OK", "image/png", (const char*)PNG, sizeof(PNG));
    } else if (!strcmp(target, "/untyped-bin")) {
        respond(s, "200 OK", nullptr, "\x01\x02\x00\x00\x00\x05\x06", 7);
    } else if (!strcmp(target, "/untyped-html")) {
        respond(s, "200 OK", nullptr, "<!DOCTYPE html><p>sniffed</p>", 29);
    } else if (!strcmp(target, "/long.html")) {
        static char body[20000];
        u32 k = 0;
        k += (u32)snprintf(body, sizeof(body), "<p>");
        while (k < 18000) body[k++] = 'w';
        k += (u32)snprintf(body + k, sizeof(body) - k, "</p>");
        respond(s, "200 OK", "text/html", body, k);
    } else if (!strcmp(target, "/huge")) {
        const u32 total = 6 * 1024 * 1024;
        char head[256];
        snprintf(head, sizeof(head), "HTTP/1.1 200 OK\r\nContent-Length: %u\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\n", total);
        send_all(s, head, (u32)strlen(head));
        static char chunk[64 * 1024];
        memset(chunk, 'y', sizeof(chunk));
        for (u32 sent = 0; sent < total && WaitForSingleObject(srv->stop, 0) == WAIT_TIMEOUT; sent += sizeof(chunk)) {
            const int k = send(s, chunk, (int)sizeof(chunk), 0);
            if (k <= 0) break;
        }
    } else if (!strcmp(target, "/stall")) {
        const char* h = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\nContent-Type: text/plain\r\n\r\npartial";
        send_all(s, h, (u32)strlen(h));
        WaitForSingleObject(srv->stop, 10000);
    } else {
        respond(s, "404 Not Found", "text/html", "<h1>Not here</h1>", 17);
    }
}

DWORD WINAPI server_main(void* p) {
    FetchServer* srv = (FetchServer*)p;
    for (;;) {
        SOCKET s = accept(srv->ls, nullptr, nullptr);
        if (s == INVALID_SOCKET) return 0;
        serve(srv, s);
        shutdown(s, SD_SEND);
        DWORD to = 1000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
        char tmp[256];
        while (recv(s, tmp, sizeof(tmp), 0) > 0) {}
        closesocket(s);
    }
}

bool server_start(FetchServer* srv) {
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd)) return false;
    srv->ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int alen = sizeof(a);
    if (srv->ls == INVALID_SOCKET || bind(srv->ls, (sockaddr*)&a, sizeof(a)) || listen(srv->ls, 16) ||
        getsockname(srv->ls, (sockaddr*)&a, &alen))
        return false;
    srv->port = ntohs(a.sin_port);
    srv->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    srv->thread = CreateThread(nullptr, 0, server_main, srv, 0, nullptr);
    return srv->thread != nullptr;
}

void server_stop(FetchServer* srv) {
    SetEvent(srv->stop);
    closesocket(srv->ls);
    WaitForSingleObject(srv->thread, 15000);
    CloseHandle(srv->thread);
    CloseHandle(srv->stop);
    WSACleanup();
}
}  // namespace

TEST(test_web_fetch, "web_fetch: local server") {
    const ToolDef* d = tool_find("web_fetch");
    CHECK(d && (d->flags & TOOL_NETWORK) && !(d->flags & TOOL_READONLY));
    if (!d) return;
    FetchServer srv = {};
    if (!server_start(&srv)) {
        CHECKF(false, "local server failed to start");
        return;
    }
    volatile bool cancel = false;
    ToolCtx ctx = {};
    ctx.cancel = &cancel;
    ToolResult r = {};
    auto fetch = [&](const char* path, const char* extra = "") {
        char json[512];
        snprintf(json, sizeof(json), "{\"url\":\"http://127.0.0.1:%u%s\"%s}", srv.port, path, extra);
        tool_result_free(&r);
        tool_run(d, &ctx, json, (u32)strlen(json), &r);
        if (g_verbose) printf("web_fetch %s ->%s\n%.600s\n", path, r.is_error ? " ERROR" : "", r.text.data);
        return r.text.data ? r.text.data : "";
    };
    char want[128];

    const char* t = fetch("/page.html");
    snprintf(want, sizeof(want), "URL: http://127.0.0.1:%u/page.html\nStatus: 200\nContent-Type: text/html; charset=utf-8\n\n", srv.port);
    CHECK(!r.is_error && !strncmp(t, want, strlen(want)));
    CHECK(strstr(t, "# Local page\n\n# Hello\n\nSee [docs](http://127.0.0.1:"));
    CHECK(strstr(t, "/docs/a.html).\n\n```js\nlet x = 1;\n```") && !strstr(t, "menu"));

    t = fetch("/data.json");
    CHECK(!r.is_error && strstr(t, "Content-Type: application/json\n\n{\"a\": [1, 2], \"s\": \"<b>not html</b>\"}"));
    // Large uniform JSON is compacted to TOON unless raw: true.
    t = fetch("/big.json");
    CHECKF(!r.is_error && strstr(t, "rows[10]{id,name,status}:\n  1,row_1,ready"), "got:\n%.400s", t);
    t = fetch("/big.json", ",\"raw\":true");
    CHECKF(!r.is_error && strstr(t, "{\"rows\":[{\"id\":1,\"name\":\"row_1\",\"status\":\"ready\"}"), "got:\n%.400s", t);
    // NDJSON is compacted to tabular TOON unless raw: true.
    t = fetch("/items.ndjson");
    CHECKF(!r.is_error && strstr(t, "[10]{id,name,status}:\n  1,item_1,ok"), "got:\n%.400s", t);
    t = fetch("/items.ndjson", ",\"raw\":true");
    CHECKF(!r.is_error && strstr(t, "{\"id\":1,\"name\":\"item_1\",\"status\":\"ok\"}\n"), "got:\n%.400s", t);
    t = fetch("/latin1.txt");
    CHECK(!r.is_error && strstr(t, "\n\ncaf\xC3\xA9"));
    t = fetch("/untyped-html");
    CHECK(!r.is_error && strstr(t, "\n\nsniffed") && !strstr(t, "<p>"));
    t = fetch("/image.png");
    CHECK(!r.is_error && strstr(t, "Binary content (20 bytes) not shown") && !strstr(t, "PNG"));
    t = fetch("/untyped-bin");
    CHECK(strstr(t, "Binary content (7 bytes)"));
    t = fetch("/nothing");
    CHECK(r.is_error && strstr(t, "Status: 404") && strstr(t, "# Not here"));

    // Output cap in characters, with a note; max_chars below the minimum is raised to 1000.
    t = fetch("/long.html", ",\"max_chars\":10");
    CHECK(!r.is_error && strstr(t, "[Content cut at 1000 of 17997 characters."));
    t = fetch("/long.html");
    CHECK(!r.is_error && !strstr(t, "[Content cut"));
    // Body over 5 MB: the start is kept, the rest dropped.
    t = fetch("/huge", ",\"max_chars\":2000");
    CHECK(!r.is_error && strstr(t, "larger than 5 MB") && strstr(t, "yyyy") && strstr(t, "[Content cut at 2000 of 5242880 characters."));

    // Scheme / host rules (refused before any connection is made).
    const char* refused[] = { R"({"url":"http://example.com/"})", R"({"url":"http://127.0.0.1.evil.com/"})",
                              R"({"url":"http://localhost@evil.com/"})", R"({"url":"ftp://127.0.0.1/"})",
                              R"({"url":"file:///C:/Windows/win.ini"})", R"({"url":"not a url"})", R"({})" };
    for (const char* j : refused) {
        tool_result_free(&r);
        tool_run(d, &ctx, j, (u32)strlen(j), &r);
        CHECKF(r.is_error && !strstr(r.text.data, "Status:"), "%s -> %s", j, r.text.data);
    }

    // Cancel flag: a stalled response returns promptly.
    cancel = true;
    t = fetch("/stall");
    CHECK(r.is_error && strstr(t, "Cancelled"));
    cancel = false;

    tool_result_free(&r);
    server_stop(&srv);
}
