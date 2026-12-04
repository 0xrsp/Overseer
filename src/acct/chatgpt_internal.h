#pragma once
// Internals shared by acct/chatgpt*.cpp (not for other areas): time, token endpoint, discovery, ID token check,
// loopback callback.
#include "acct/chatgpt.h"
#include "core/vec.h"
#include "net/http.h"
#include "net/oauth.h"

u64 chatgpt_unix_now();
i32 chatgpt_callback_port();                    // -1 = default (1455, else ephemeral)
bool chatgpt_open_browser(const char* url);     // system browser (or the test seam)

// Token endpoint answer (secrets are malloc'ed by oauth_tokens_parse; free with chatgpt_token_reply_free).
struct ChatGptTokenReply {
    OAuthTokens tok;
    char scope[256];
    u64 earliest_refresh_at;    // unix seconds (0 = not given)
    HttpResult http;
};
void chatgpt_token_reply_free(ChatGptTokenReply* r);
// POSTs the form to <issuer>/api/accounts/oauth/token. True on 2xx with an access token; else tok.error holds the
// OAuth error code (or a transport message) and http the status.
bool chatgpt_token_post(const OAuthField* fields, u32 count, ChatGptTokenReply* out, const volatile bool* cancel);

// OpenID discovery: jwks_uri and revocation_endpoint of the issuer.
struct ChatGptDiscovery {
    char jwks_uri[512];
    char revocation_endpoint[512];
};
bool chatgpt_discover(ChatGptDiscovery* out, char* err, u32 cap, const volatile bool* cancel);

// ID token check (signature against the JWKS, RS256 only; iss, aud = client_id, exp, nonce). Fills the identity.
struct ChatGptIdentity {
    char subject[128];
    char email[256];
    char name[128];
};
bool chatgpt_id_token_verify(const char* jwt, const char* jwks, u32 jwks_len, const char* issuer, const char* client_id,
                             const char* nonce, u64 now, ChatGptIdentity* out, char* err, u32 cap);
// Payload claims of a JWT without verifying it (tests, diagnostics). False when malformed.
bool chatgpt_jwt_payload(const char* jwt, Vec<char>* json_out);

// Loopback callback for the authorization response, keeping the issued client_id the new-registration callback
// carries (net/oauth's OAuthCallback has no field for it).
struct ChatGptCallback {
    char code[2048];
    char state[512];
    char client_id[128];
    char scope[256];
    char error[128];
    char error_description[256];
};
OAuthWait chatgpt_callback_wait(OAuthLoopback* lb, u32 timeout_ms, const volatile bool* cancel, const char* expected_state,
                                ChatGptCallback* out);
