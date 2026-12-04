// Scripted provider for the agent loop tests: an HTTP/1.1 server on 127.0.0.1 answering each POST with the next
// queued response (Anthropic-style SSE or an error body) and recording every request (head + body).
// Declared (without a header) in the test_loop*.cpp files:
//   struct LoopSrv; LoopSrv* lsrv_start(); u16 lsrv_port(const LoopSrv*);
//   void lsrv_push(LoopSrv*, u32 status, const char* headers, const char* body, u32 hold_at = ~0u);
//   u32 lsrv_requests(LoopSrv*); bool lsrv_request(LoopSrv*, u32 i, Vec<char>* head, Vec<char>* body);
//   void lsrv_release(LoopSrv*); void lsrv_stop(LoopSrv*);
// hold_at: send that many body bytes, then wait for lsrv_release (or stop) before the rest.
#include "core/json.h"
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 LSRV_MAX = 32;
constexpr u32 LSRV_REQ_MAX = 8u * 1024 * 1024;
constexpr u32 CHUNK = 160;

struct Resp {
    u32 status;
    char headers[1024];
    char* body;
    u32 len;
    u32 hold_at;
};

struct Rec {
    char* head;
    char* body;
};

}  // namespace

struct LoopSrv {
    SOCKET sock;
    u16 port;
    HANDLE stop, release, accept_thread;
    CRITICAL_SECTION cs;
    Resp resp[LSRV_MAX];
    u32 resp_count, resp_next;
    Rec reqs[LSRV_MAX];
    u32 req_count;
    HANDLE conns[LSRV_MAX * 2];
    u32 conn_count;
};

namespace {

struct Conn {
    LoopSrv* srv;
    SOCKET s;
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

bool send_chunk(SOCKET s, const char* p, u32 n) {
    char h[32];
    snprintf(h, sizeof(h), "%x\r\n", n);
    return send_all(s, h, (u32)strlen(h)) && send_all(s, p, n) && send_all(s, "\r\n", 2);
}

bool read_request(SOCKET s, Rec* r) {
    char* buf = (char*)malloc(LSRV_REQ_MAX + 1);
    if (!buf) return false;
    u32 n = 0;
    char* end = nullptr;
    while (!end && n < LSRV_REQ_MAX) {
        const int k = recv(s, buf + n, (int)(LSRV_REQ_MAX - n), 0);
        if (k <= 0) break;
        n += (u32)k;
        buf[n] = 0;
        end = strstr(buf, "\r\n\r\n");
    }
    if (!end) { free(buf); return false; }
    u32 clen = 0;
    for (const char* p = buf; p < end; ++p)
        if ((p == buf || p[-1] == '\n') && !_strnicmp(p, "Content-Length:", 15)) clen = (u32)strtoul(p + 15, nullptr, 10);
    const u32 head_len = (u32)(end - buf) + 4;
    if (clen > LSRV_REQ_MAX - head_len) clen = LSRV_REQ_MAX - head_len;
    while (n < head_len + clen) {
        const int k = recv(s, buf + n, (int)(head_len + clen - n), 0);
        if (k <= 0) break;
        n += (u32)k;
    }
    r->head = (char*)malloc(head_len + 1);
    r->body = (char*)malloc(clen + 1);
    if (r->head) {
        memcpy(r->head, buf, head_len);
        r->head[head_len] = 0;
    }
    if (r->body) {
        const u32 got = n - head_len < clen ? n - head_len : clen;
        memcpy(r->body, buf + head_len, got);
        r->body[got] = 0;
    }
    free(buf);
    return r->head && r->body;
}

void respond(LoopSrv* srv, SOCKET s, const Resp* r) {
    char head[1400];
    const bool ok = r->status >= 200 && r->status < 300;
    snprintf(head, sizeof(head), "HTTP/1.1 %u %s\r\nTransfer-Encoding: chunked\r\nContent-Type: %s\r\nConnection: close\r\n%s\r\n",
             r->status, ok ? "OK" : "Error", ok ? "text/event-stream" : "application/json", r->headers);
    if (!send_all(s, head, (u32)strlen(head))) return;
    for (u32 off = 0; off < r->len;) {
        if (off == r->hold_at) {
            HANDLE hs[2] = { srv->stop, srv->release };
            if (WaitForMultipleObjects(2, hs, FALSE, 10000) != WAIT_OBJECT_0 + 1) return;
        }
        u32 n = r->len - off < CHUNK ? r->len - off : CHUNK;
        if (off < r->hold_at && off + n > r->hold_at) n = r->hold_at - off;
        if (!send_chunk(s, r->body + off, n)) return;
        off += n;
    }
    send_all(s, "0\r\n\r\n", 5);
}

DWORD WINAPI conn_thread(void* p) {
    Conn c = *(Conn*)p;
    free(p);
    LoopSrv* srv = c.srv;
    Rec r = {};
    if (read_request(c.s, &r)) {
        Resp resp = {};
        bool have = false;
        EnterCriticalSection(&srv->cs);
        if (srv->req_count < LSRV_MAX) srv->reqs[srv->req_count++] = r;
        else { free(r.head); free(r.body); }
        if (srv->resp_next < srv->resp_count) {
            resp = srv->resp[srv->resp_next++];
            have = true;
        }
        LeaveCriticalSection(&srv->cs);
        static const char none[] = "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"no scripted response\"}}";
        if (!have) resp = { 400, "", (char*)none, (u32)sizeof(none) - 1, ~0u };
        respond(srv, c.s, &resp);
    } else {
        free(r.head);
        free(r.body);
    }
    shutdown(c.s, SD_SEND);
    DWORD to = 2000;
    setsockopt(c.s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    char tmp[256];
    while (recv(c.s, tmp, sizeof(tmp), 0) > 0) {}
    closesocket(c.s);
    return 0;
}

DWORD WINAPI accept_thread(void* p) {
    LoopSrv* srv = (LoopSrv*)p;
    for (;;) {
        SOCKET s = accept(srv->sock, nullptr, nullptr);
        if (s == INVALID_SOCKET) {
            if (WaitForSingleObject(srv->stop, 0) == WAIT_OBJECT_0) return 0;
            continue;
        }
        Conn* c = (Conn*)malloc(sizeof(Conn));
        HANDLE t = nullptr;
        EnterCriticalSection(&srv->cs);
        if (c && srv->conn_count < ARRAY_COUNT(srv->conns)) {
            *c = { srv, s };
            t = CreateThread(nullptr, 0, conn_thread, c, 0, nullptr);
            if (t) srv->conns[srv->conn_count++] = t;
        }
        LeaveCriticalSection(&srv->cs);
        if (!t) {
            free(c);
            closesocket(s);
        }
    }
}

}  // namespace

LoopSrv* lsrv_start() {
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return nullptr;
    LoopSrv* srv = (LoopSrv*)calloc(1, sizeof(LoopSrv));
    srv->sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int alen = sizeof(a);
    if (srv->sock == INVALID_SOCKET || bind(srv->sock, (sockaddr*)&a, sizeof(a)) != 0 || listen(srv->sock, 16) != 0 ||
        getsockname(srv->sock, (sockaddr*)&a, &alen) != 0) {
        if (srv->sock != INVALID_SOCKET) closesocket(srv->sock);
        free(srv);
        WSACleanup();
        return nullptr;
    }
    srv->port = ntohs(a.sin_port);
    srv->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    srv->release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    InitializeCriticalSection(&srv->cs);
    srv->accept_thread = CreateThread(nullptr, 0, accept_thread, srv, 0, nullptr);
    return srv;
}

u16 lsrv_port(const LoopSrv* srv) { return srv->port; }

void lsrv_push(LoopSrv* srv, u32 status, const char* headers, const char* body, u32 hold_at) {
    EnterCriticalSection(&srv->cs);
    if (srv->resp_count < LSRV_MAX) {
        Resp* r = &srv->resp[srv->resp_count++];
        r->status = status;
        snprintf(r->headers, sizeof(r->headers), "%s", headers ? headers : "");
        r->len = (u32)strlen(body);
        r->body = (char*)malloc(r->len + 1);
        memcpy(r->body, body, r->len + 1);
        r->hold_at = hold_at;
    }
    LeaveCriticalSection(&srv->cs);
}

u32 lsrv_requests(LoopSrv* srv) {
    EnterCriticalSection(&srv->cs);
    const u32 n = srv->req_count;
    LeaveCriticalSection(&srv->cs);
    return n;
}

bool lsrv_request(LoopSrv* srv, u32 i, Vec<char>* head, Vec<char>* body) {
    EnterCriticalSection(&srv->cs);
    const bool ok = i < srv->req_count;
    if (ok) {
        if (head) buf_append(head, srv->reqs[i].head, (u32)strlen(srv->reqs[i].head));
        if (body) buf_append(body, srv->reqs[i].body, (u32)strlen(srv->reqs[i].body));
    }
    LeaveCriticalSection(&srv->cs);
    return ok;
}

void lsrv_release(LoopSrv* srv) { SetEvent(srv->release); }

void lsrv_stop(LoopSrv* srv) {
    if (!srv) return;
    SetEvent(srv->stop);
    closesocket(srv->sock);
    WaitForSingleObject(srv->accept_thread, INFINITE);
    CloseHandle(srv->accept_thread);
    for (u32 i = 0; i < srv->conn_count; ++i) {
        WaitForSingleObject(srv->conns[i], INFINITE);
        CloseHandle(srv->conns[i]);
    }
    for (u32 i = 0; i < srv->resp_count; ++i) free(srv->resp[i].body);
    for (u32 i = 0; i < srv->req_count; ++i) {
        free(srv->reqs[i].head);
        free(srv->reqs[i].body);
    }
    DeleteCriticalSection(&srv->cs);
    CloseHandle(srv->stop);
    CloseHandle(srv->release);
    free(srv);
    WSACleanup();
}
