// OAuth helpers: PKCE / base64url vectors, authorization URL, loopback listener (driven by a winsock client thread),
// token parsing and the token request against the 127.0.0.1 test server.
#include "net/oauth.h"
#include "test.h"
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

struct TestHttpServer;
TestHttpServer* ths_start();
u16 ths_port(const TestHttpServer* srv);
void ths_stop(TestHttpServer* srv);

TEST(test_oauth_base64url, "net: oauth base64url") {
    char b[64];
    CHECK(base64url_encode(b, sizeof(b), "", 0) == 0 && b[0] == 0);
    CHECK(base64url_encode(b, sizeof(b), "f", 1) == 2 && !strcmp(b, "Zg"));
    CHECK(base64url_encode(b, sizeof(b), "fo", 2) == 3 && !strcmp(b, "Zm8"));
    CHECK(base64url_encode(b, sizeof(b), "foo", 3) == 4 && !strcmp(b, "Zm9v"));
    CHECK(base64url_encode(b, sizeof(b), "foob", 4) == 6 && !strcmp(b, "Zm9vYg"));
    const u8 bin[] = { 0xFB, 0xFF, 0xBF };
    CHECK(base64url_encode(b, sizeof(b), bin, 3) == 4 && !strcmp(b, "-_-_"));
    CHECK(base64url_encode(b, 4, "foo", 3) == 0 && b[0] == 0);       // no room for the NUL
    u8 d[16];
    CHECK(base64url_decode(d, sizeof(d), "-_-_", 4) == 3 && !memcmp(d, bin, 3));
    CHECK(base64url_decode(d, sizeof(d), "Zm9vYg==", 8) == 4 && !memcmp(d, "foob", 4));
    CHECK(base64url_decode(d, sizeof(d), "Zm9vYg", 6) == 4);
    CHECK(base64url_decode(d, sizeof(d), "Zm9v!g", 6) == ~0u);
    CHECK(base64url_decode(d, sizeof(d), "Z", 1) == ~0u);
    CHECK(base64url_decode(d, 2, "Zm9v", 4) == ~0u);
    for (u32 n = 0; n < 12; ++n) {      // round trip
        u8 src[12];
        for (u32 i = 0; i < n; ++i) src[i] = (u8)(i * 37 + n);
        const u32 len = base64url_encode(b, sizeof(b), src, n);
        CHECK(base64url_decode(d, sizeof(d), b, len) == n && !memcmp(d, src, n));
    }
}

TEST(test_oauth_pkce, "net: oauth PKCE (RFC 7636 appendix B)") {
    OAuthPkce p;
    CHECK(oauth_pkce_from_verifier(&p, "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"));
    CHECK(!strcmp(p.challenge, "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM"));
    CHECK(!oauth_pkce_from_verifier(&p, "short"));
    CHECK(!oauth_pkce_from_verifier(&p, "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjX+"));
    OAuthPkce a, b;
    CHECK(oauth_pkce_new(&a) && oauth_pkce_new(&b));
    CHECK(strlen(a.verifier) == 43 && strlen(a.challenge) == 43 && strcmp(a.verifier, b.verifier) != 0);
    OAuthPkce again;
    CHECK(oauth_pkce_from_verifier(&again, a.verifier) && !strcmp(again.challenge, a.challenge));
    char s1[64], s2[64];
    CHECK(oauth_state_new(s1, sizeof(s1)) && oauth_state_new(s2, sizeof(s2)));
    CHECK(strlen(s1) == 43 && strcmp(s1, s2) != 0);
    CHECK(!oauth_state_new(s1, 43));
    u8 h[32];
    CHECK(oauth_sha256("abc", 3, h) && h[0] == 0xBA && h[1] == 0x78 && h[31] == 0xAD);
}

TEST(test_oauth_authorize_url, "net: oauth authorization URL") {
    const OAuthField extra[] = { { "prompt", "login" }, { "skip", nullptr } };
    OAuthAuthorize a = {};
    a.endpoint = "https://auth.example.test/oauth/authorize";
    a.client_id = "app 1";
    a.redirect_uri = "http://127.0.0.1:1455/auth/callback";
    a.scope = "openid profile";
    a.state = "st";
    a.code_challenge = "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM";
    a.extra = extra;
    a.extra_count = 2;
    Vec<char> u = {};
    CHECK(oauth_authorize_url(&a, &u));
    const char* want = "https://auth.example.test/oauth/authorize?response_type=code&client_id=app%201"
                       "&redirect_uri=http%3A%2F%2F127.0.0.1%3A1455%2Fauth%2Fcallback&scope=openid%20profile"
                       "&code_challenge=E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM&code_challenge_method=S256&state=st"
                       "&prompt=login";
    CHECKF(u.data && !strcmp(u.data, want) && u.count == strlen(want), "%s", u.data ? u.data : "");
    vec_free(&u);
    a.endpoint = "https://auth.example.test/authorize?tenant=x";
    a.scope = a.code_challenge = nullptr;
    a.extra_count = 0;
    CHECK(oauth_authorize_url(&a, &u));
    CHECK(u.data && !strcmp(u.data, "https://auth.example.test/authorize?tenant=x&response_type=code&client_id=app%201"
                                     "&redirect_uri=http%3A%2F%2F127.0.0.1%3A1455%2Fauth%2Fcallback&state=st"));
    vec_free(&u);
}

// ---- loopback listener ----

namespace {

struct Client {
    u16 port;
    const char* requests[6];    // sent one connection each, in order
    u32 count;
    char responses[6][1024];
};

DWORD WINAPI client_thread(void* p) {
    Client* c = (Client*)p;
    for (u32 i = 0; i < c->count; ++i) {
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a = {};
        a.sin_family = AF_INET;
        a.sin_port = htons(c->port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, (sockaddr*)&a, sizeof(a)) == 0) {
            send(s, c->requests[i], (int)strlen(c->requests[i]), 0);
            shutdown(s, SD_SEND);
            DWORD to = 10000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&to, sizeof(to));
            u32 n = 0;
            int k;
            while (n < sizeof(c->responses[i]) - 1 && (k = recv(s, c->responses[i] + n, (int)(sizeof(c->responses[i]) - 1 - n), 0)) > 0)
                n += (u32)k;
            c->responses[i][n] = 0;
        }
        closesocket(s);
    }
    return 0;
}

}  // namespace

TEST(test_oauth_loopback, "net: oauth loopback redirect listener") {
    OAuthLoopback lb;
    char err[128];
    CHECKF(oauth_loopback_open(&lb, 0, "/auth/callback", err, sizeof(err)), "%s", err);
    CHECK(lb.port != 0);
    char uri[128], want[128];
    oauth_loopback_redirect_uri(&lb, uri, sizeof(uri));
    snprintf(want, sizeof(want), "http://127.0.0.1:%u/auth/callback", lb.port);
    CHECK(!strcmp(uri, want));

    // Oversized head, wrong path, wrong state, no code: all refused; then the real redirect.
    char* huge = (char*)malloc(40000);
    memset(huge, 'a', 39999);
    memcpy(huge, "GET /auth/callback?code=", 24);
    huge[39999] = 0;
    static Client cl = {};
    cl.port = lb.port;
    cl.requests[0] = huge;
    cl.requests[1] = "GET /favicon.ico HTTP/1.1\r\nHost: x\r\n\r\n";
    cl.requests[2] = "GET /auth/callback?code=abc&state=WRONG HTTP/1.1\r\nHost: x\r\n\r\n";
    cl.requests[3] = "GET /auth/callback?state=st1 HTTP/1.1\r\nHost: x\r\n\r\n";
    cl.requests[4] = "GET /auth/callback?code=c%2Fde+f&state=st1&scope=x HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    cl.count = 5;
    HANDLE t = CreateThread(nullptr, 0, client_thread, &cl, 0, nullptr);
    OAuthCallback cb;
    CHECK(oauth_loopback_wait(&lb, 20000, nullptr, "st1", &cb) == OAUTH_WAIT_OK);
    WaitForSingleObject(t, 20000);
    CloseHandle(t);
    free(huge);
    CHECK(!strcmp(cb.code, "c/de f") && !strcmp(cb.state, "st1") && cb.error[0] == 0);
    CHECK(strstr(cl.responses[0], "400") || cl.responses[0][0] == 0);
    CHECK(strstr(cl.responses[1], "HTTP/1.1 404"));
    CHECK(strstr(cl.responses[2], "HTTP/1.1 400"));
    CHECK(strstr(cl.responses[3], "HTTP/1.1 400"));
    CHECK(strstr(cl.responses[4], "HTTP/1.1 200") && strstr(cl.responses[4], "Signed in"));

    // An error redirect is a result too.
    cl = {};
    cl.port = lb.port;
    cl.requests[0] = "GET /auth/callback?error=access_denied&error_description=User+said+no&state=st2 HTTP/1.1\r\n\r\n";
    cl.count = 1;
    t = CreateThread(nullptr, 0, client_thread, &cl, 0, nullptr);
    CHECK(oauth_loopback_wait(&lb, 20000, nullptr, nullptr, &cb) == OAUTH_WAIT_OK);
    WaitForSingleObject(t, 20000);
    CloseHandle(t);
    CHECK(!strcmp(cb.error, "access_denied") && !strcmp(cb.error_description, "User said no") && cb.code[0] == 0);
    CHECK(strstr(cl.responses[0], "200") && strstr(cl.responses[0], "Sign-in failed"));

    // Timeout and cancel.
    ULONGLONG t0 = GetTickCount64();
    CHECK(oauth_loopback_wait(&lb, 200, nullptr, nullptr, &cb) == OAUTH_WAIT_TIMEOUT);
    CHECK(GetTickCount64() - t0 < 2000);
    volatile bool cancel = true;
    CHECK(oauth_loopback_wait(&lb, 10000, &cancel, nullptr, &cb) == OAUTH_WAIT_CANCELLED);
    oauth_loopback_close(&lb);
    CHECK(oauth_loopback_wait(&lb, 100, nullptr, nullptr, &cb) == OAUTH_WAIT_FAILED);
    CHECK(!oauth_loopback_open(&lb, 0, "no-slash", err, sizeof(err)) && err[0]);
}

// ---- tokens ----

TEST(test_oauth_tokens_parse, "net: oauth token response parsing") {
    OAuthTokens t = {};
    const char* ok = "{\"access_token\":\"AT\",\"token_type\":\"Bearer\",\"expires_in\":3599,\"refresh_token\":\"RT\","
                     "\"id_token\":\"x.y.z\",\"scope\":\"openid\"}";
    CHECK(oauth_tokens_parse(ok, (u32)strlen(ok), &t));
    CHECK(t.access_token && !strcmp(t.access_token, "AT") && t.refresh_token && !strcmp(t.refresh_token, "RT"));
    CHECK(t.id_token && !strcmp(t.id_token, "x.y.z") && !strcmp(t.token_type, "Bearer") && t.expires_in == 3599);
    const char* err = "{\"error\":\"invalid_grant\",\"error_description\":\"expired\"}";
    CHECK(!oauth_tokens_parse(err, (u32)strlen(err), &t));
    CHECK(!t.access_token && !strcmp(t.error, "invalid_grant") && !strcmp(t.error_description, "expired"));
    CHECK(!oauth_tokens_parse("[1,2]", 5, &t) && t.error[0]);
    CHECK(!oauth_tokens_parse("{\"access_token\":", 16, &t) && t.error[0]);
    CHECK(!oauth_tokens_parse("{\"access_token\":5}", 18, &t) && !strcmp(t.error, "no access_token in response"));
    oauth_tokens_free(&t);
    CHECK(!t.access_token);
}

TEST(test_oauth_token_request, "net: oauth token request (local server)") {
    TestHttpServer* srv = ths_start();
    CHECK(srv);
    if (!srv) return;
    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/token", ths_port(srv));
    OAuthField f[] = { { "grant_type", "authorization_code" }, { "code", "good" },
                       { "redirect_uri", "http://127.0.0.1:1/cb" }, { "code_verifier", "v" }, { "client_id", nullptr } };
    OAuthTokens t = {};
    HttpResult res;
    CHECKF(oauth_token_request(url, f, ARRAY_COUNT(f), &t, &res), "%s", t.error);
    CHECK(res.status == 200 && t.access_token && !strcmp(t.access_token, "at-123") && t.expires_in == 3600);
    CHECK(t.refresh_token && !strcmp(t.refresh_token, "rt-456"));
    f[1].value = "bad";
    CHECK(!oauth_token_request(url, f, ARRAY_COUNT(f), &t, &res));
    CHECK(res.status == 400 && !t.access_token && !strcmp(t.error, "invalid_grant"));
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/missing", ths_port(srv));
    CHECK(!oauth_token_request(url, f, ARRAY_COUNT(f), &t, &res));
    CHECK(res.status == 404 && !strcmp(t.error, "token endpoint returned HTTP 404"));
    oauth_tokens_free(&t);
    ths_stop(srv);
}
