// Sign in with ChatGPT: the loopback callback (RFC 8252 7.3) on the socket net/oauth opened. Like oauth_loopback_wait,
// plus the issued client_id and the granted scope that the new-registration callback carries.
#include "acct/chatgpt_internal.h"
#include "core/str.h"
#include "net/url.h"
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 MAX_REQUEST = 16 * 1024;
constexpr u32 CLIENT_TIMEOUT_MS = 5000;
constexpr u32 POLL_MS = 100;

const char PAGE_OK[] =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>Signed in</title></head>"
    "<body style=\"font-family:sans-serif;margin:3em\"><h2>Signed in with ChatGPT \xE2\x80\x94 you can close this tab and "
    "return to multi-acc-ade.</h2></body></html>";
const char PAGE_ERROR[] =
    "<!doctype html><html><head><meta charset=\"utf-8\"><title>Sign-in not completed</title></head>"
    "<body style=\"font-family:sans-serif;margin:3em\"><h2>Sign-in not completed \xE2\x80\x94 you can close this tab and "
    "return to multi-acc-ade.</h2></body></html>";
}  // namespace

static bool readable(SOCKET s, u32 ms) {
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

static bool read_head(SOCKET s, char* buf, u32 cap, const volatile bool* cancel) {
    u32 n = 0;
    const ULONGLONG deadline = GetTickCount64() + CLIENT_TIMEOUT_MS;
    while (!(cancel && *cancel) && GetTickCount64() < deadline) {
        if (!readable(s, POLL_MS)) continue;
        const int got = recv(s, buf + n, (int)(cap - 1 - n), 0);
        if (got <= 0) return false;
        n += (u32)got;
        buf[n] = 0;
        if (strstr(buf, "\r\n\r\n") || strstr(buf, "\n\n")) return true;
        if (n >= cap - 1) return false;
    }
    return false;
}

// One connection; true when it carried the authorization response (written to out).
static bool handle(SOCKET c, const OAuthLoopback* lb, const volatile bool* cancel, const char* expected_state, ChatGptCallback* out) {
    char* req = (char*)malloc(MAX_REQUEST);
    if (!req) return false;
    ChatGptCallback* cb = (ChatGptCallback*)calloc(1, sizeof(ChatGptCallback));
    bool done = false;
    const char* target = nullptr;
    char* tend = nullptr;
    if (cb && read_head(c, req, MAX_REQUEST, cancel) && !strncmp(req, "GET ", 4)) {
        target = req + 4;
        tend = strchr((char*)target, ' ');
        const char* line_end = strpbrk(req, "\r\n");
        if (!tend || (line_end && tend > line_end)) target = nullptr;
    }
    if (!target) {
        respond(c, "400 Bad Request", "text/plain", "Bad request");
    } else {
        *tend = 0;
        char* q = strchr((char*)target, '?');
        if (q) *q++ = 0;
        const char* query = q ? q : "";
        if (strcmp(target, lb->path) != 0) {
            respond(c, "404 Not Found", "text/plain", "Not found");
        } else {
            const bool has_code = url_query_get(query, "code", cb->code, sizeof(cb->code)) && cb->code[0];
            const bool has_err = url_query_get(query, "error", cb->error, sizeof(cb->error)) && cb->error[0];
            url_query_get(query, "state", cb->state, sizeof(cb->state));
            url_query_get(query, "client_id", cb->client_id, sizeof(cb->client_id));
            url_query_get(query, "scope", cb->scope, sizeof(cb->scope));
            url_query_get(query, "error_description", cb->error_description, sizeof(cb->error_description));
            const bool state_ok = !expected_state || !strcmp(expected_state, cb->state);
            if ((!has_code && !has_err) || !state_ok) {
                respond(c, "400 Bad Request", "text/html; charset=utf-8", PAGE_ERROR);
            } else {
                if (has_err) cb->code[0] = 0;
                respond(c, "200 OK", "text/html; charset=utf-8", has_err ? PAGE_ERROR : PAGE_OK);
                *out = *cb;
                done = true;
            }
        }
    }
    if (cb) {
        SecureZeroMemory(cb, sizeof(*cb));
        free(cb);
    }
    SecureZeroMemory(req, MAX_REQUEST);
    free(req);
    return done;
}

OAuthWait chatgpt_callback_wait(OAuthLoopback* lb, u32 timeout_ms, const volatile bool* cancel, const char* expected_state,
                                ChatGptCallback* out) {
    *out = {};
    const SOCKET ls = (SOCKET)lb->sock;
    if (ls == INVALID_SOCKET) return OAUTH_WAIT_FAILED;
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        if (cancel && *cancel) return OAUTH_WAIT_CANCELLED;
        if (GetTickCount64() >= deadline) return OAUTH_WAIT_TIMEOUT;
        if (!readable(ls, POLL_MS)) continue;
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
        const bool got = loopback && handle(c, lb, cancel, expected_state, out);
        closesocket(c);
        if (got) return OAUTH_WAIT_OK;
    }
}
