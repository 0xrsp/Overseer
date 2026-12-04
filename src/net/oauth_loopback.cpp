// One-shot loopback redirect listener (RFC 8252 7.3): 127.0.0.1 only, bounded requests, polled cancel / timeout.
#include "net/oauth.h"
#include "net/url.h"
#include "core/str.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

constexpr u32 MAX_REQUEST = 16 * 1024;
constexpr u32 CLIENT_TIMEOUT_MS = 5000;
constexpr u32 POLL_MS = 100;

static const char PAGE_OK[] =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>Signed in</title></head>"
    "<body style=\"font-family:sans-serif;margin:3em\"><h2>Signed in \xE2\x80\x94 you can close this tab.</h2></body></html>";
static const char PAGE_ERROR[] =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>Sign-in failed</title></head>"
    "<body style=\"font-family:sans-serif;margin:3em\"><h2>Sign-in failed \xE2\x80\x94 you can close this tab and try "
    "again.</h2></body></html>";
static const char PAGE_BAD[] = "Bad request";

static void set_err(char* err, u32 cap, const char* what) {
    if (err && cap) snprintf(err, cap, "%s (winsock %d)", what, WSAGetLastError());
}

bool oauth_loopback_open(OAuthLoopback* lb, u16 port, const char* path, char* err, u32 err_cap) {
    *lb = {};
    lb->sock = (u64)INVALID_SOCKET;
    if (err && err_cap) err[0] = 0;
    if (!path || path[0] != '/' || strlen(path) >= sizeof(lb->path)) {
        if (err && err_cap) str_copy(err, err_cap, "bad redirect path");
        return false;
    }
    str_copy(lb->path, sizeof(lb->path), path);
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
        if (err && err_cap) str_copy(err, err_cap, "WSAStartup failed");
        return false;
    }
    lb->wsa = true;
    SOCKET s = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) {
        set_err(err, err_cap, "socket failed");
        oauth_loopback_close(lb);
        return false;
    }
    BOOL excl = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&excl, sizeof(excl));
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int alen = sizeof(a);
    if (bind(s, (sockaddr*)&a, sizeof(a)) != 0 || listen(s, 8) != 0 || getsockname(s, (sockaddr*)&a, &alen) != 0) {
        set_err(err, err_cap, "cannot listen on 127.0.0.1");
        closesocket(s);
        oauth_loopback_close(lb);
        return false;
    }
    lb->sock = (u64)s;
    lb->port = ntohs(a.sin_port);
    return true;
}

void oauth_loopback_redirect_uri(const OAuthLoopback* lb, char* out, u32 cap) {
    if (cap) snprintf(out, cap, "http://127.0.0.1:%u%s", lb->port, lb->path);
}

void oauth_loopback_close(OAuthLoopback* lb) {
    if (lb->sock != (u64)INVALID_SOCKET) closesocket((SOCKET)lb->sock);
    lb->sock = (u64)INVALID_SOCKET;
    if (lb->wsa) WSACleanup();
    lb->wsa = false;
}

// Waits until s is readable; false on timeout / error.
static bool wait_readable(SOCKET s, u32 ms) {
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(s, &rs);
    timeval tv = { (long)(ms / 1000), (long)(ms % 1000) * 1000 };
    return select(0, &rs, nullptr, nullptr, &tv) == 1;
}

static void respond(SOCKET s, const char* status, const char* type, const char* body) {
    char head[256];
    const int blen = (int)strlen(body);
    const int n = snprintf(head, sizeof(head),
                           "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %d\r\nCache-Control: no-store\r\n"
                           "Connection: close\r\n\r\n",
                           status, type, blen);
    send(s, head, n, 0);
    send(s, body, blen, 0);
    shutdown(s, SD_SEND);
}

// Reads the request head (up to the blank line) into buf; false when it's too big, too slow or malformed.
static bool read_head(SOCKET s, char* buf, u32 cap, const volatile bool* cancel) {
    u32 n = 0;
    const ULONGLONG deadline = GetTickCount64() + CLIENT_TIMEOUT_MS;
    for (;;) {
        if (cancel && *cancel) return false;
        if (GetTickCount64() >= deadline) return false;
        if (!wait_readable(s, POLL_MS)) continue;
        const int got = recv(s, buf + n, (int)(cap - 1 - n), 0);
        if (got <= 0) return false;
        n += (u32)got;
        buf[n] = 0;
        if (strstr(buf, "\r\n\r\n") || strstr(buf, "\n\n")) return true;
        if (n >= cap - 1) return false;
    }
}

// Handles one connection. Returns true when it carried the authorization response.
static bool handle_client(SOCKET c, const OAuthLoopback* lb, const volatile bool* cancel, const char* expected_state,
                          OAuthCallback* out) {
    char* req = (char*)malloc(MAX_REQUEST);
    if (!req) return false;
    bool done = false;
    if (!read_head(c, req, MAX_REQUEST, cancel)) {
        respond(c, "400 Bad Request", "text/plain", PAGE_BAD);
    } else {
        // "GET <target> HTTP/1.x"
        const char* target = !strncmp(req, "GET ", 4) ? req + 4 : nullptr;
        const char* tend = target ? strchr(target, ' ') : nullptr;
        const char* line_end = strpbrk(req, "\r\n");
        if (!target || !tend || (line_end && tend > line_end)) {
            respond(c, "400 Bad Request", "text/plain", PAGE_BAD);
        } else {
            *(char*)tend = 0;
            char* q = strchr((char*)target, '?');
            if (q) *q++ = 0;
            if (strcmp(target, lb->path) != 0) {
                respond(c, "404 Not Found", "text/plain", "Not found");
            } else {
                OAuthCallback cb = {};
                const char* query = q ? q : "";
                const bool has_code = url_query_get(query, "code", cb.code, sizeof(cb.code)) && cb.code[0];
                const bool has_err = url_query_get(query, "error", cb.error, sizeof(cb.error)) && cb.error[0];
                url_query_get(query, "state", cb.state, sizeof(cb.state));
                url_query_get(query, "error_description", cb.error_description, sizeof(cb.error_description));
                const bool state_ok = !expected_state || !strcmp(expected_state, cb.state);
                if ((!has_code && !has_err) || !state_ok) {
                    respond(c, "400 Bad Request", "text/html; charset=utf-8", PAGE_ERROR);
                } else {
                    if (has_err) cb.code[0] = 0;
                    respond(c, "200 OK", "text/html; charset=utf-8", has_err ? PAGE_ERROR : PAGE_OK);
                    *out = cb;
                    done = true;
                }
                SecureZeroMemory(&cb, sizeof(cb));
            }
        }
    }
    SecureZeroMemory(req, MAX_REQUEST);
    free(req);
    return done;
}

OAuthWait oauth_loopback_wait(OAuthLoopback* lb, u32 timeout_ms, const volatile bool* cancel, const char* expected_state,
                              OAuthCallback* out) {
    *out = {};
    const SOCKET ls = (SOCKET)lb->sock;
    if (ls == INVALID_SOCKET) return OAUTH_WAIT_FAILED;
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (cancel && *cancel) return OAUTH_WAIT_CANCELLED;
        if (GetTickCount64() >= deadline) return OAUTH_WAIT_TIMEOUT;
        if (!wait_readable(ls, POLL_MS)) continue;
        sockaddr_in peer = {};
        int plen = sizeof(peer);
        SOCKET c = accept(ls, (sockaddr*)&peer, &plen);
        if (c == INVALID_SOCKET) {
            const int e = WSAGetLastError();
            if (e == WSAECONNRESET || e == WSAEWOULDBLOCK || e == WSAEINTR) continue;
            return OAUTH_WAIT_FAILED;
        }
        const bool loopback = plen >= (int)sizeof(sockaddr_in) && peer.sin_family == AF_INET &&
                              (ntohl(peer.sin_addr.s_addr) >> 24) == 127;
        bool got = false;
        if (loopback) got = handle_client(c, lb, cancel, expected_state, out);
        closesocket(c);
        if (got) return OAUTH_WAIT_OK;
    }
}
