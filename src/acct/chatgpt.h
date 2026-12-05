#pragma once
// Sign in with ChatGPT, ChatGPT plan usage for open-source apps (developers.openai.com/siwc/token-sharing-open-source,
// read 2026-12-04). No client id to register: the first sign-in of an account registers a client dynamically
// (client_id=dynamic_agent_client + agent_name_hint + ext_agent_host_id) and the callback returns the issued
// `oaiapp_...` id, saved with the account and reused for re-sign-in, refresh and revocation.
//
//   authorize   <issuer>/api/accounts/authorize (system browser), PKCE S256 + state + nonce,
//               redirect http://127.0.0.1:<port>/auth/callback (1455 preferred, any port allowed)
//               scope "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct",
//               resource https://api.openai.com/v1
//   token       <issuer>/api/accounts/oauth/token (authorization_code / refresh_token, form, no secret)
//   revocation  from <issuer>/.well-known/openid-configuration (refresh token, token_type_hint)
//   inference   POST https://api.openai.com/v1/responses, Authorization: Bearer <access token>, store:false,
//               stream:true (llm/openai_chatgpt.h); models: GET https://api.openai.com/v1/models ({models:[...]})
//
// Credentials of an account (ChatGptCreds) live in Windows Credential Manager under the account's target (one JSON
// blob, acct_secret_*). Signing out clears the tokens but keeps the registration (client id, identity). The host id
// (one per installation) and the "welcome shown" flag live in chatgpt.ini in the config folder.
//
// Threading: everything here may run on any thread except where noted; refreshes of one account are serialized
// across threads and processes (named mutex), so a rotating refresh token is never used twice.
#include "zc/types.h"

constexpr const char* CHATGPT_ISSUER = "https://auth.openai.com";
constexpr const char* CHATGPT_API_BASE = "https://api.openai.com";     // + /v1/responses, /v1/models
constexpr const char* CHATGPT_RESOURCE = "https://api.openai.com/v1";
constexpr const char* CHATGPT_SCOPE = "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct";
constexpr const char* CHATGPT_PLAN_SCOPE = "chatgpt.tokens.use.direct";
constexpr const char* CHATGPT_AGENT_NAME = "Overseer";      // shown on OpenAI's consent page
constexpr const char* CHATGPT_USAGE_URL = "https://chatgpt.com/settings/usage";
constexpr u32 CHATGPT_REFRESH_MARGIN_S = 300;      // refresh when less than 5 minutes are left

struct ChatGptCreds {
    // registration (kept on sign-out)
    char client_id[128];        // issued "oaiapp_..." id
    char subject[128];          // validated id_token `sub`
    char email[256];
    char name[128];
    // session (cleared on sign-out)
    char id_token[4096];        // kept for id_token_hint on re-sign-in
    char access_token[10240];
    char refresh_token[2048];
    char scope[256];            // granted scopes, space-separated
    u64 expires_at;             // unix seconds
    u64 earliest_refresh_at;    // unix seconds (0 = not given)
    u64 saved_at;               // unix seconds
};

// Loads / saves the account's blob. Load false when there is none (or it is unreadable).
bool chatgpt_creds_load(u32 account_id, ChatGptCreds* out);
bool chatgpt_creds_save(u32 account_id, const ChatGptCreds* c);
void chatgpt_creds_wipe(ChatGptCreds* c);          // SecureZeroMemory
bool chatgpt_has_tokens(const ChatGptCreds* c);    // a refresh or access token is present
bool chatgpt_plan_granted(const char* scope);      // the scope list holds chatgpt.tokens.use.direct
// UI summary without secrets (UI thread; reads Credential Manager).
struct ChatGptStatus {
    bool registered, signed_in, plan;
    char email[256];
    char name[128];
    u64 expires_at;
};
bool chatgpt_status(u32 account_id, ChatGptStatus* out);

// Pure refresh decision: refresh when `now` is within the margin of expiry (or past it), honoring
// earliest_refresh_at unless the token is about to expire anyway (< 60 s) or `force` is set.
bool chatgpt_needs_refresh(u64 now, u64 expires_at, u64 earliest_refresh_at, bool force);

enum ChatGptTokenResult : u8 {
    CGT_OK,
    CGT_SIGNED_OUT,             // no tokens: sign in
    CGT_NEED_SIGNIN,            // the refresh token is no longer usable (tokens were cleared): sign in again
    CGT_ERROR,                  // temporary (network, 5xx): credentials kept, try later
};
// A usable access token for the account in `out` (refreshed and persisted first when near expiry, or when `force`).
// `rejected` (optional): the access token a request just got 401 for; when the stored one differs, another thread
// already refreshed and no new refresh is made.
u8 chatgpt_tokens_fresh(u32 account_id, ChatGptCreds* out, bool force, const char* rejected, char* err, u32 err_cap);

// Sign out: revokes the refresh token at OpenAI (blocking, bounded retries), then clears the tokens. True when the
// revocation was confirmed; false (tokens cleared anyway) with a message otherwise.
bool chatgpt_sign_out(u32 account_id, char* msg, u32 cap);

// ---- sign-in (background job; poll from the UI thread) ----

enum ChatGptSignInState : u8 { SIGNIN_WAITING = 1, SIGNIN_EXCHANGING, SIGNIN_OK, SIGNIN_FAILED, SIGNIN_CANCELLED };
struct ChatGptSignIn;
// Starts the flow on its own thread: listener, system browser, callback (5 min), code exchange, ID token check.
// account_id 0 = new registration; else re-sign-in with the account's saved client id (and id_token / email hints).
// `force_consent` asks for the consent screen again (enabling plan usage after a decline). `notify` (optional) is
// called from the worker when the state changes. Null when it couldn't start (reason in err).
ChatGptSignIn* chatgpt_signin_start(u32 account_id, bool force_consent, void (*notify)(), char* err, u32 cap);
u8 chatgpt_signin_state(const ChatGptSignIn* s);
const char* chatgpt_signin_message(const ChatGptSignIn* s);    // failure reason (SIGNIN_FAILED)
// SIGNIN_OK only: identity of the result (no secrets).
void chatgpt_signin_identity(const ChatGptSignIn* s, char* email, u32 email_cap, bool* plan);
// SIGNIN_OK only: stores the result as the account's credentials (new registrations: the account just added).
bool chatgpt_signin_save(ChatGptSignIn* s, u32 account_id, char* err, u32 cap);
void chatgpt_signin_cancel(ChatGptSignIn* s);
void chatgpt_signin_release(ChatGptSignIn* s);       // cancels a running flow; s must not be used afterwards

// ---- installation-wide settings (chatgpt.ini in the config folder) ----

// Stable opaque host id "urn:uuid:<v4>", created on first use (kept in memory only with --ini none).
bool chatgpt_host_id(char* out, u32 cap);
bool chatgpt_welcome_shown();
void chatgpt_set_welcome_shown();

// ---- test seams ----

// Overrides the issuer / API base (tests: a 127.0.0.1 fake server) and the callback port (0 = ephemeral);
// null = defaults. The host file override replaces chatgpt.ini.
void chatgpt_set_endpoints(const char* issuer, const char* api_base, i32 callback_port = -1);
void chatgpt_set_host_file(const char* path8);
const char* chatgpt_issuer();
const char* chatgpt_api_base();
// Replaces the shell open (zc/shellopen.h) of the authorize URL (tests act as the browser). The URL holds an id_token hint: secret.
void chatgpt_set_browser(void (*open)(const char* url, void* user), void* user);
