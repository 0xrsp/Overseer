// Fake OpenAI authorization server on 127.0.0.1 for the Sign in with ChatGPT tests (tests/test_chatgpt.cpp):
//   GET  /.well-known/openid-configuration   discovery (jwks_uri, revocation_endpoint)
//   GET  /jwks                               the test RSA key
//   POST /api/accounts/oauth/token           authorization_code (PKCE checked) and refresh_token (rotating)
//   POST /revoke                             revocation (counted)
// It signs ID tokens with a fresh 2048-bit RSA key (BCrypt). Also acts as the browser: fake_browser_open() records
// the authorize request and redirects to the loopback callback. Nothing here talks to the internet.
#include "acct/chatgpt.h"
#include "core/json.h"
#include "core/str.h"
#include "net/http.h"
#include "net/oauth.h"
#include "net/url.h"
#include "test_chatgpt.h"
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {
constexpr u32 MAX_CONNS = 128;
constexpr u32 MAX_REQ = 256 * 1024;

struct Server {
    SOCKET ls;
    HANDLE stop, accept_thread;
    CRITICAL_SECTION cs;
    HANDLE conns[MAX_CONNS];
    u32 nconns;
    BCRYPT_KEY_HANDLE key;
    char jwks[2048];
};
Server s_srv;

struct Req {
    char method[16];
    char target[1024];
    char* body;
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

void reply(SOCKET s, const char* status, const char* body) {
    char head[256];
    const u32 len = (u32)strlen(body);
    snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
             status, len);
    if (send_all(s, head, (u32)strlen(head))) send_all(s, body, len);
}

bool read_req(SOCKET s, Req* r) {
    char* buf = (char*)malloc(MAX_REQ + 1);
    if (!buf) return false;
    u32 n = 0;
    char* he = nullptr;
    while (!he && n < MAX_REQ) {
        const int k = recv(s, buf + n, (int)(MAX_REQ - n), 0);
        if (k <= 0) break;
        n += (u32)k;
        buf[n] = 0;
        he = strstr(buf, "\r\n\r\n");
    }
    if (!he || sscanf(buf, "%15s %1023s", r->method, r->target) != 2) {
        free(buf);
        return false;
    }
    u32 clen = 0;
    for (const char* p = buf; p < he; ++p)
        if ((p == buf || p[-1] == '\n') && !_strnicmp(p, "Content-Length:", 15)) clen = (u32)strtoul(p + 15, nullptr, 10);
    const u32 hl = (u32)(he - buf) + 4;
    if (clen > MAX_REQ - hl) clen = MAX_REQ - hl;
    while (n < hl + clen) {
        const int k = recv(s, buf + n, (int)(hl + clen - n), 0);
        if (k <= 0) break;
        n += (u32)k;
    }
    const u32 bl = n - hl < clen ? n - hl : clen;
    r->body = (char*)malloc(bl + 1);
    if (r->body) {
        memcpy(r->body, buf + hl, bl);
        r->body[bl] = 0;
    }
    free(buf);
    return r->body != nullptr;
}

void b64(char* out, u32 cap, const void* p, u32 n) { base64url_encode(out, cap, p, n); }

// Signs {header}.{payload} with the test key.
bool sign_jwt(const char* header, const char* payload, char* out, u32 cap) {
    char h[512], p[2048];
    b64(h, sizeof(h), header, (u32)strlen(header));
    b64(p, sizeof(p), payload, (u32)strlen(payload));
    char signing[2600];
    snprintf(signing, sizeof(signing), "%s.%s", h, p);
    u8 hash[32];
    if (!oauth_sha256(signing, (u32)strlen(signing), hash)) return false;
    BCRYPT_PKCS1_PADDING_INFO pad = { BCRYPT_SHA256_ALGORITHM };
    u8 sig[512];
    ULONG sl = 0;
    if (BCryptSignHash(s_srv.key, &pad, hash, 32, sig, sizeof(sig), &sl, BCRYPT_PAD_PKCS1) != 0) return false;
    char sb[1024];
    b64(sb, sizeof(sb), sig, sl);
    return (u32)snprintf(out, cap, "%s.%s", signing, sb) < cap;
}

void token_reply(SOCKET s, FakeAuth* fa) {
    const u64 now = (u64)time(nullptr);
    char payload[1024], idt[4096];
    snprintf(payload, sizeof(payload),
             "{\"iss\":\"%s\",\"aud\":\"%s\",\"sub\":\"%s\",\"email\":\"tester@example.invalid\",\"name\":\"Test User\","
             "\"nonce\":\"%s\",\"iat\":%llu,\"exp\":%llu}",
             fa->issuer, fa->id_aud[0] ? fa->id_aud : fa->client_id, fa->subject, fa->id_nonce[0] ? fa->id_nonce : fa->nonce,
             (unsigned long long)now, (unsigned long long)(now + (fa->id_expired ? 0 : 3600) - (fa->id_expired ? 7200 : 0)));
    sign_jwt(fa->id_alg_none ? "{\"alg\":\"none\",\"kid\":\"k1\"}" : "{\"alg\":\"RS256\",\"kid\":\"k1\",\"typ\":\"JWT\"}", payload, idt,
             sizeof(idt));
    if (fa->id_tamper) idt[strlen(idt) - 3] = idt[strlen(idt) - 3] == 'A' ? 'B' : 'A';
    const LONG n = InterlockedIncrement(&fa->access_n);
    char body[8192];
    snprintf(body, sizeof(body),
             "{\"access_token\":\"at-%ld\",\"refresh_token\":\"%s\",\"id_token\":\"%s\",\"token_type\":\"Bearer\","
             "\"expires_in\":3600,\"scope\":\"%s\"}",
             n, fa->refresh_valid, idt,
             fa->grant_plan ? "chatgpt.tokens.use.direct email offline_access openid profile resource.invoke"
                            : "email offline_access openid profile");
    reply(s, "200 OK", body);
}

void route(SOCKET s, const Req* r, FakeAuth* fa) {
    char v[2048], w[2048];
    if (!strcmp(r->target, "/.well-known/openid-configuration")) {
        char body[1024];
        snprintf(body, sizeof(body),
                 "{\"issuer\":\"%s\",\"authorization_endpoint\":\"%s/api/accounts/authorize\",\"token_endpoint\":\"%s/api/accounts/"
                 "oauth/token\",\"jwks_uri\":\"%s/jwks\",\"revocation_endpoint\":\"%s/revoke\"}",
                 fa->issuer, fa->issuer, fa->issuer, fa->issuer, fa->issuer);
        reply(s, "200 OK", body);
    } else if (!strcmp(r->target, "/jwks")) {
        reply(s, "200 OK", s_srv.jwks);
    } else if (!strcmp(r->target, "/api/accounts/oauth/token") && !strcmp(r->method, "POST")) {
        url_query_get(r->body, "grant_type", v, sizeof(v));
        char res[256] = "";
        url_query_get(r->body, "resource", res, sizeof(res));
        url_query_get(r->body, "client_id", w, sizeof(w));
        const bool client_ok = !strcmp(w, fa->client_id) && !strcmp(res, "https://api.openai.com/v1");
        if (!strcmp(v, "authorization_code")) {
            InterlockedIncrement(&fa->exchanges);
            char code[128] = "", verifier[256] = "", redirect[256] = "";
            url_query_get(r->body, "code", code, sizeof(code));
            url_query_get(r->body, "code_verifier", verifier, sizeof(verifier));
            url_query_get(r->body, "redirect_uri", redirect, sizeof(redirect));
            OAuthPkce p = {};
            const bool pkce_ok = oauth_pkce_from_verifier(&p, verifier) && !strcmp(p.challenge, fa->challenge);
            fa->exchange_ok = client_ok && pkce_ok && !strcmp(code, "good-code") && !strcmp(redirect, fa->redirect);
            if (fa->exchange_ok) token_reply(s, fa);
            else reply(s, "400 Bad Request", "{\"error\":\"invalid_grant\",\"error_description\":\"bad exchange\"}");
        } else if (!strcmp(v, "refresh_token")) {
            url_query_get(r->body, "refresh_token", w, sizeof(w));
            const bool scope_absent = !url_query_get(r->body, "scope", v, sizeof(v));
            EnterCriticalSection(&s_srv.cs);
            const bool ok = client_ok && scope_absent && !strcmp(w, fa->refresh_valid);
            if (ok) {
                InterlockedIncrement(&fa->refreshes);
                snprintf(fa->refresh_valid, sizeof(fa->refresh_valid), "rt-%ld", fa->refreshes + 1);   // rotation
            }
            LeaveCriticalSection(&s_srv.cs);
            if (ok && fa->refresh_delay_ms) Sleep(fa->refresh_delay_ms);
            if (fa->refresh_fail_503) reply(s, "503 Service Unavailable", "{\"error\":\"temporarily_unavailable\"}");
            else if (ok) token_reply(s, fa);
            else reply(s, "400 Bad Request", "{\"error\":\"invalid_grant\"}");
        } else {
            reply(s, "400 Bad Request", "{\"error\":\"unsupported_grant_type\"}");
        }
    } else if (!strcmp(r->target, "/revoke") && !strcmp(r->method, "POST")) {
        url_query_get(r->body, "token", v, sizeof(v));
        url_query_get(r->body, "client_id", w, sizeof(w));
        char hint[64] = "";
        url_query_get(r->body, "token_type_hint", hint, sizeof(hint));
        str_copy(fa->last_revoked, sizeof(fa->last_revoked), v);
        if (!strcmp(w, fa->client_id) && !strcmp(hint, "refresh_token")) InterlockedIncrement(&fa->revokes);
        reply(s, "200 OK", "");
    } else {
        reply(s, "404 Not Found", "{}");
    }
}

FakeAuth* s_fa;

DWORD WINAPI conn_thread(void* p) {
    SOCKET c = (SOCKET)(UINT_PTR)p;
    Req r = {};
    if (read_req(c, &r)) route(c, &r, s_fa);
    free(r.body);
    shutdown(c, SD_SEND);
    DWORD to = 2000;
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
    char tmp[256];
    while (recv(c, tmp, sizeof(tmp), 0) > 0) {}
    closesocket(c);
    return 0;
}

DWORD WINAPI accept_thread(void*) {
    for (;;) {
        SOCKET c = accept(s_srv.ls, nullptr, nullptr);
        if (c == INVALID_SOCKET) {
            if (WaitForSingleObject(s_srv.stop, 0) == WAIT_OBJECT_0) return 0;
            continue;
        }
        EnterCriticalSection(&s_srv.cs);
        HANDLE t = s_srv.nconns < MAX_CONNS ? CreateThread(nullptr, 0, conn_thread, (void*)(UINT_PTR)c, 0, nullptr) : nullptr;
        if (t) s_srv.conns[s_srv.nconns++] = t;
        LeaveCriticalSection(&s_srv.cs);
        if (!t) closesocket(c);
    }
}

bool make_key() {
    if (BCryptGenerateKeyPair(BCRYPT_RSA_ALG_HANDLE, &s_srv.key, 2048, 0) != 0 || BCryptFinalizeKeyPair(s_srv.key, 0) != 0) return false;
    u8 blob[1024];
    ULONG n = 0;
    if (BCryptExportKey(s_srv.key, nullptr, BCRYPT_RSAPUBLIC_BLOB, blob, sizeof(blob), &n, 0) != 0) return false;
    const BCRYPT_RSAKEY_BLOB* h = (const BCRYPT_RSAKEY_BLOB*)blob;
    char e[32], m[600];
    b64(e, sizeof(e), blob + sizeof(*h), h->cbPublicExp);
    b64(m, sizeof(m), blob + sizeof(*h) + h->cbPublicExp, h->cbModulus);
    snprintf(s_srv.jwks, sizeof(s_srv.jwks),
             "{\"keys\":[{\"kty\":\"EC\",\"kid\":\"k0\"},{\"kty\":\"RSA\",\"kid\":\"k1\",\"use\":\"sig\",\"alg\":\"RS256\",\"n\":\"%s\","
             "\"e\":\"%s\"}]}",
             m, e);
    return true;
}

void on_redirect_done(void*, const HttpResult*) {}

}  // namespace

const char* fake_jwks() { return s_srv.jwks; }

bool fake_sign(const char* header, const char* payload, char* out, u32 cap) { return sign_jwt(header, payload, out, cap); }

bool fake_auth_start(FakeAuth* fa) {
    *fa = {};
    s_fa = fa;
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return false;
    s_srv = {};
    if (!make_key()) return false;
    s_srv.ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int al = sizeof(a);
    if (s_srv.ls == INVALID_SOCKET || bind(s_srv.ls, (sockaddr*)&a, sizeof(a)) != 0 || listen(s_srv.ls, 64) != 0 ||
        getsockname(s_srv.ls, (sockaddr*)&a, &al) != 0)
        return false;
    fa->port = ntohs(a.sin_port);
    snprintf(fa->issuer, sizeof(fa->issuer), "http://127.0.0.1:%u", fa->port);
    str_copy(fa->client_id, sizeof(fa->client_id), "oaiapp_test123");
    str_copy(fa->subject, sizeof(fa->subject), "user-sub-1");
    str_copy(fa->refresh_valid, sizeof(fa->refresh_valid), "rt-1");
    fa->grant_plan = true;
    s_srv.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    InitializeCriticalSection(&s_srv.cs);
    s_srv.accept_thread = CreateThread(nullptr, 0, accept_thread, nullptr, 0, nullptr);
    return s_srv.accept_thread != nullptr;
}

void fake_auth_stop(FakeAuth* fa) {
    SetEvent(s_srv.stop);
    closesocket(s_srv.ls);
    if (s_srv.accept_thread) {
        WaitForSingleObject(s_srv.accept_thread, INFINITE);
        CloseHandle(s_srv.accept_thread);
    }
    for (u32 i = 0; i < s_srv.nconns; ++i) {
        WaitForSingleObject(s_srv.conns[i], INFINITE);
        CloseHandle(s_srv.conns[i]);
    }
    DeleteCriticalSection(&s_srv.cs);
    CloseHandle(s_srv.stop);
    if (s_srv.key) BCryptDestroyKey(s_srv.key);
    s_srv = {};
    s_fa = nullptr;
    WSACleanup();
    (void)fa;
}

// The "browser": records the authorize request, then follows the redirect the authorization server would send.
void fake_browser_open(const char* url, void* user) {
    FakeAuth* fa = (FakeAuth*)user;
    const char* q = strchr(url, '?');
    q = q ? q + 1 : "";
    FakeAuthorize* a = &fa->authorize;
    *a = {};
    str_copy(a->endpoint, sizeof(a->endpoint), url);
    if (char* p = strchr(a->endpoint, '?')) *p = 0;
    url_query_get(q, "client_id", a->client_id, sizeof(a->client_id));
    url_query_get(q, "response_type", a->response_type, sizeof(a->response_type));
    url_query_get(q, "redirect_uri", a->redirect_uri, sizeof(a->redirect_uri));
    url_query_get(q, "scope", a->scope, sizeof(a->scope));
    url_query_get(q, "resource", a->resource, sizeof(a->resource));
    url_query_get(q, "state", a->state, sizeof(a->state));
    url_query_get(q, "nonce", a->nonce, sizeof(a->nonce));
    url_query_get(q, "code_challenge", a->code_challenge, sizeof(a->code_challenge));
    url_query_get(q, "code_challenge_method", a->method, sizeof(a->method));
    url_query_get(q, "ext_agent_host_id", a->host_id, sizeof(a->host_id));
    a->has_agent_name = url_query_get(q, "agent_name_hint", a->agent_name, sizeof(a->agent_name));
    a->has_id_token_hint = url_query_get(q, "id_token_hint", a->id_token_hint, sizeof(a->id_token_hint));
    url_query_get(q, "login_hint", a->login_hint, sizeof(a->login_hint));
    a->has_prompt = url_query_get(q, "prompt", a->prompt, sizeof(a->prompt));
    str_copy(fa->challenge, sizeof(fa->challenge), a->code_challenge);
    str_copy(fa->nonce, sizeof(fa->nonce), a->nonce);
    str_copy(fa->redirect, sizeof(fa->redirect), a->redirect_uri);
    InterlockedIncrement(&fa->opened);
    if (fa->browser_ignores) return;        // user never finishes: the test cancels

    Vec<char> target = {};
    buf_append(&target, a->redirect_uri, (u32)strlen(a->redirect_uri));
    Vec<char> qs = {};
    if (fa->browser_declines) {
        url_form_add(&qs, "error", "access_denied");
        url_form_add(&qs, "state", a->state);
    } else {
        url_form_add(&qs, "code", "good-code");
        url_form_add(&qs, "scope", "chatgpt.tokens.use.direct email offline_access openid profile resource.invoke");
        url_form_add(&qs, "state", a->state);
        const char* cid = fa->callback_client_id[0] ? fa->callback_client_id : fa->client_id;
        if (strcmp(a->client_id, "dynamic_agent_client") == 0 || fa->callback_client_id[0]) url_form_add(&qs, "client_id", cid);
    }
    buf_append(&target, "?", 1);
    buf_append(&target, qs.data, qs.count);
    buf_append(&target, "", 1);
    HttpRequest req = {};
    req.url = target.data;
    HttpHandlers h = {};
    h.on_done = on_redirect_done;
    HttpCall* c = http_start(&req, &h);
    if (c) http_release(c);
    vec_free(&target);
    vec_free(&qs);
}
