#pragma once
// Generic OAuth 2.1 helpers for native apps (RFC 8252 loopback redirect + RFC 7636 PKCE): randomness and hashing
// through BCrypt, the authorization URL, a one-shot loopback redirect listener and the token endpoint request.
// No provider's client ids or endpoints live here. Tokens are secrets: never log them.
#include "core/vec.h"
#include "net/http.h"

// ---- primitives ----

bool oauth_random(void* out, u32 n);                            // BCryptGenRandom (system RNG)
bool oauth_sha256(const void* data, u32 n, u8 out[32]);
// base64url without padding. Encode returns the length (0 when it doesn't fit; out NUL-terminated);
// decode accepts missing or present padding and returns the byte count, or ~0u on bad input / no room.
u32 base64url_encode(char* out, u32 cap, const void* data, u32 n);
u32 base64url_decode(void* out, u32 cap, const char* s, u32 len);

struct OAuthPkce {
    char verifier[64];      // 43 chars: base64url of 32 random bytes
    char challenge[64];     // base64url(SHA-256(verifier)), method S256
};
bool oauth_pkce_new(OAuthPkce* p);
bool oauth_pkce_from_verifier(OAuthPkce* p, const char* verifier);     // RFC 7636: 43..128 unreserved chars
bool oauth_state_new(char* out, u32 cap);                              // 43 chars of base64url randomness (cap >= 44)

// ---- authorization URL ----

struct OAuthField {
    const char* name;
    const char* value;
};

struct OAuthAuthorize {
    const char* endpoint;           // may already contain a query string
    const char* client_id;
    const char* redirect_uri;
    const char* scope;              // space-separated (null = omitted)
    const char* state;
    const char* code_challenge;     // S256 (null = no PKCE)
    const OAuthField* extra;        // provider-specific parameters
    u32 extra_count;
};
// Appends the full URL (response_type=code) to out, NUL-terminated (count excludes the NUL).
bool oauth_authorize_url(const OAuthAuthorize* a, Vec<char>* out);

// ---- loopback redirect listener ----

struct OAuthLoopback {
    u64 sock;               // listening SOCKET (~0 when closed)
    u16 port;
    char path[128];         // "/callback"
    bool wsa;               // WSAStartup done
};

struct OAuthCallback {
    char code[2048];
    char state[512];
    char error[128];                // the authorization server's error code ("access_denied"), "" on success
    char error_description[256];
};

enum OAuthWait : u8 { OAUTH_WAIT_OK, OAUTH_WAIT_TIMEOUT, OAUTH_WAIT_CANCELLED, OAUTH_WAIT_FAILED };

// Listens on 127.0.0.1:port (0 = ephemeral) for GET <path>. False on failure (message in err).
bool oauth_loopback_open(OAuthLoopback* lb, u16 port, const char* path, char* err, u32 err_cap);
// "http://127.0.0.1:<port><path>"
void oauth_loopback_redirect_uri(const OAuthLoopback* lb, char* out, u32 cap);
// Waits for the redirect: answers it with a small HTML page and fills `out` (code + state, or error). Requests from
// non-loopback peers, for other paths, without code / error, or with a state other than expected_state (when not
// null) are answered with an error page and waiting continues. Returns OK once a code or error was received.
OAuthWait oauth_loopback_wait(OAuthLoopback* lb, u32 timeout_ms, const volatile bool* cancel, const char* expected_state,
                              OAuthCallback* out);
void oauth_loopback_close(OAuthLoopback* lb);

// ---- token endpoint ----

struct OAuthTokens {
    char* access_token;             // malloc'ed (null when absent); oauth_tokens_free wipes and frees them
    char* refresh_token;
    char* id_token;
    char token_type[32];
    u64 expires_in;                 // seconds, 0 when absent
    char error[128];                // OAuth error code from the endpoint, or a transport / parse problem
    char error_description[256];
};
void oauth_tokens_free(OAuthTokens* t);
// Parses a token endpoint JSON response. True when it holds an access_token.
bool oauth_tokens_parse(const char* json, u32 len, OAuthTokens* out);
// POSTs the form fields (grant_type, code, redirect_uri, code_verifier, client_id, refresh_token, ...) to token_url
// and parses the answer. True on 2xx with an access_token; otherwise out->error says why (res has HTTP details).
bool oauth_token_request(const char* token_url, const OAuthField* fields, u32 count, OAuthTokens* out, HttpResult* res,
                         const volatile bool* cancel = nullptr);
