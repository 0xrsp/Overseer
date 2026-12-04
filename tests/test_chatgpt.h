#pragma once
// Fake OpenAI authorization server + browser for the Sign in with ChatGPT tests (tests/test_chatgpt_server.cpp).
#include "core/types.h"

struct FakeAuthorize {                  // what the "browser" was asked to open
    char endpoint[256];
    char client_id[128], response_type[32], redirect_uri[256], scope[256], resource[128];
    char state[128], nonce[128], code_challenge[128], method[16], host_id[96];
    char agent_name[64], id_token_hint[4096], login_hint[256], prompt[32];
    bool has_agent_name, has_id_token_hint, has_prompt;
};

struct FakeAuth {
    u16 port;
    char issuer[64];
    char client_id[64];                 // the issued registration
    char subject[64];
    char refresh_valid[64];             // the refresh token the server currently accepts (rotates)
    bool grant_plan;                    // token response scope holds chatgpt.tokens.use.direct
    // browser behaviour
    bool browser_declines, browser_ignores;
    char callback_client_id[64];        // a different client id in the callback (reauth mismatch)
    // ID token faults
    bool id_tamper, id_alg_none, id_expired;
    char id_aud[64], id_nonce[64];
    // refresh behaviour
    u32 refresh_delay_ms;
    bool refresh_fail_503;
    // recorded
    FakeAuthorize authorize;
    char challenge[128], nonce[128], redirect[256];
    volatile long opened, exchanges, refreshes, revokes, access_n;
    bool exchange_ok;
    char last_revoked[64];
};

bool fake_auth_start(FakeAuth* fa);
void fake_auth_stop(FakeAuth* fa);
void fake_browser_open(const char* url, void* user);    // pass fa as user
const char* fake_jwks();
bool fake_sign(const char* header, const char* payload, char* out, u32 cap);
