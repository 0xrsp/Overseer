// Sign in with ChatGPT: the authorization flow on a worker thread (developers.openai.com/siwc/token-sharing-open-source/
// sign-in): loopback listener, system browser, callback, code exchange, ID token + plan permission check.
#include "acct/accounts.h"
#include "acct/chatgpt_internal.h"
#include "core/str.h"
#include <windows.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 SIGNIN_TIMEOUT_MS = 5 * 60 * 1000;
constexpr u16 PREFERRED_PORT = 1455;
constexpr const char* CALLBACK_PATH = "/auth/callback";
constexpr const char* DYNAMIC_CLIENT = "dynamic_agent_client";
}  // namespace

struct ChatGptSignIn {
    std::atomic<u8> state;
    std::atomic<i32> refs;          // caller + worker
    volatile bool cancel;
    void (*notify)();
    bool force_consent;
    bool reauth;                    // prev holds the account's registration
    char host_id[64];
    char msg[512];
    ChatGptCreds prev;
    ChatGptCreds result;
};

static void job_free(ChatGptSignIn* s) {
    chatgpt_creds_wipe(&s->prev);
    chatgpt_creds_wipe(&s->result);
    free(s);
}

static void job_unref(ChatGptSignIn* s) {
    if (s->refs.fetch_sub(1) == 1) job_free(s);
}

static void set_state(ChatGptSignIn* s, u8 st) {
    s->state.store(st);
    if (s->notify) s->notify();
}

static u8 fail(ChatGptSignIn* s, const char* fmt, const char* a = "") {
    snprintf(s->msg, sizeof(s->msg), fmt, a);
    return s->cancel ? (u8)SIGNIN_CANCELLED : (u8)SIGNIN_FAILED;
}

static bool open_listener(OAuthLoopback* lb, char* err, u32 cap) {
    const i32 port = chatgpt_callback_port();
    if (port >= 0) return oauth_loopback_open(lb, (u16)port, CALLBACK_PATH, err, cap);
    // 1455 is the documented example; any port works ("only the port may vary"), so fall back to an ephemeral one.
    return oauth_loopback_open(lb, PREFERRED_PORT, CALLBACK_PATH, err, cap) || oauth_loopback_open(lb, 0, CALLBACK_PATH, err, cap);
}

static bool build_url(const ChatGptSignIn* s, const char* redirect, const char* state, const char* nonce, const OAuthPkce* pkce,
                      Vec<char>* url) {
    char endpoint[600];
    snprintf(endpoint, sizeof(endpoint), "%s/api/accounts/authorize", chatgpt_issuer());
    OAuthField extra[8];
    u32 n = 0;
    extra[n++] = { "resource", CHATGPT_RESOURCE };
    extra[n++] = { "nonce", nonce };
    extra[n++] = { "ext_agent_host_id", s->host_id };
    if (!s->reauth) extra[n++] = { "agent_name_hint", CHATGPT_AGENT_NAME };
    if (s->reauth && s->prev.id_token[0]) extra[n++] = { "id_token_hint", s->prev.id_token };
    if (s->reauth && s->prev.email[0]) extra[n++] = { "login_hint", s->prev.email };
    if (s->force_consent) extra[n++] = { "prompt", "consent" };
    OAuthAuthorize a = {};
    a.endpoint = endpoint;
    a.client_id = s->reauth ? s->prev.client_id : DYNAMIC_CLIENT;
    a.redirect_uri = redirect;
    a.scope = CHATGPT_SCOPE;
    a.state = state;
    a.code_challenge = pkce->challenge;
    a.extra = extra;
    a.extra_count = n;
    return vec_reserve(url, 32 * 1024) && oauth_authorize_url(&a, url);
}

static bool fetch_jwks(const char* uri, Vec<char>* out, char* err, u32 cap, const volatile bool* cancel) {
    HttpRequest req = {};
    req.method = "GET";
    req.url = uri;
    req.headers = "Accept: application/json\r\n";
    req.connect_timeout_ms = 30000;
    req.idle_timeout_ms = 60000;
    req.max_response_bytes = 1024 * 1024;
    HttpResult res = {};
    if (http_request_sync(&req, out, &res, cancel) && res.status == 200) return true;
    snprintf(err, cap, "couldn't load OpenAI's signing keys (%s)", res.status ? "unexpected HTTP status" : res.error[0] ? res.error : "no response");
    return false;
}

// Code  tokens  verified identity in s->result.
static u8 exchange(ChatGptSignIn* s, const ChatGptCallback* cb, const char* client_id, const char* redirect, const OAuthPkce* pkce,
                   const char* nonce) {
    set_state(s, SIGNIN_EXCHANGING);
    const OAuthField f[] = {
        { "grant_type", "authorization_code" },
        { "client_id", client_id },
        { "code", cb->code },
        { "code_verifier", pkce->verifier },
        { "redirect_uri", redirect },
        { "resource", CHATGPT_RESOURCE },
    };
    ChatGptTokenReply* r = (ChatGptTokenReply*)calloc(1, sizeof(ChatGptTokenReply));
    if (!r) return fail(s, "Out of memory");
    u8 st = SIGNIN_OK;
    ChatGptDiscovery disc;
    Vec<char> jwks = {};
    char why[256] = "";
    ChatGptIdentity id = {};
    if (!chatgpt_token_post(f, ARRAY_COUNT(f), r, &s->cancel)) {
        st = !strcmp(r->tok.error, "invalid_grant") ? fail(s, "The sign-in code was rejected (invalid_grant). Please try again.")
                                                    : fail(s, "Couldn't finish the sign-in: %s", r->tok.error);
    } else if (!r->tok.id_token || !r->tok.refresh_token) {
        st = fail(s, "OpenAI's answer lacks the ID token or refresh token.");
    } else if (!chatgpt_discover(&disc, why, sizeof(why), &s->cancel) || !disc.jwks_uri[0] ||
               !fetch_jwks(disc.jwks_uri, &jwks, why, sizeof(why), &s->cancel)) {
        st = fail(s, "Couldn't verify the sign-in: %s", why[0] ? why : "no key set");
    } else if (!chatgpt_id_token_verify(r->tok.id_token, jwks.data, jwks.count, chatgpt_issuer(), client_id, nonce,
                                        chatgpt_unix_now(), &id, why, sizeof(why))) {
        st = fail(s, "Couldn't verify the sign-in: %s", why);
    } else if (s->reauth && s->prev.subject[0] && strcmp(s->prev.subject, id.subject) != 0) {
        st = fail(s, "You signed in with a different ChatGPT account than this one. Add it as a new account instead.");
    } else if (strlen(r->tok.access_token) >= sizeof(s->result.access_token) ||
               strlen(r->tok.refresh_token) >= sizeof(s->result.refresh_token) ||
               strlen(r->tok.id_token) >= sizeof(s->result.id_token)) {
        st = fail(s, "OpenAI's tokens are larger than this version can store.");
    } else {
        ChatGptCreds* c = &s->result;
        const u64 now = chatgpt_unix_now();
        str_copy(c->client_id, sizeof(c->client_id), client_id);
        str_copy(c->subject, sizeof(c->subject), id.subject);
        str_copy(c->email, sizeof(c->email), id.email);
        str_copy(c->name, sizeof(c->name), id.name);
        str_copy(c->id_token, sizeof(c->id_token), r->tok.id_token);
        str_copy(c->access_token, sizeof(c->access_token), r->tok.access_token);
        str_copy(c->refresh_token, sizeof(c->refresh_token), r->tok.refresh_token);
        // The token response's granted scopes decide plan usage (the callback's are informational).
        str_copy(c->scope, sizeof(c->scope), r->scope[0] ? r->scope : cb->scope);
        c->expires_at = now + (r->tok.expires_in ? r->tok.expires_in : 3600);
        c->earliest_refresh_at = r->earliest_refresh_at;
        c->saved_at = now;
    }
    if (jwks.data) SecureZeroMemory(jwks.data, jwks.cap);
    vec_free(&jwks);
    chatgpt_token_reply_free(r);
    free(r);
    return st;
}

static u8 run(ChatGptSignIn* s) {
    OAuthLoopback lb;
    char err[256];
    if (!open_listener(&lb, err, sizeof(err))) return fail(s, "Couldn't listen for the browser's answer: %s", err);
    char redirect[160], state[64], nonce[64];
    OAuthPkce pkce;
    oauth_loopback_redirect_uri(&lb, redirect, sizeof(redirect));
    u8 st = SIGNIN_OK;
    Vec<char> url = {};
    ChatGptCallback* cb = (ChatGptCallback*)calloc(1, sizeof(ChatGptCallback));
    if (!cb || !oauth_pkce_new(&pkce) || !oauth_state_new(state, sizeof(state)) || !oauth_state_new(nonce, sizeof(nonce))) {
        st = fail(s, "Couldn't prepare the sign-in (system random number generator).");
    } else if (!build_url(s, redirect, state, nonce, &pkce, &url)) {
        st = fail(s, "Couldn't build the sign-in address.");
    } else {
        const bool opened = chatgpt_open_browser(url.data);
        SecureZeroMemory(url.data, url.cap);        // may hold the id_token hint
        if (!opened) {
            st = fail(s, "Couldn't open the web browser.");
        } else {
            const OAuthWait w = chatgpt_callback_wait(&lb, SIGNIN_TIMEOUT_MS, &s->cancel, state, cb);
            if (w == OAUTH_WAIT_CANCELLED) st = SIGNIN_CANCELLED;
            else if (w == OAUTH_WAIT_TIMEOUT) st = fail(s, "No answer from the browser within 5 minutes.");
            else if (w != OAUTH_WAIT_OK) st = fail(s, "The local sign-in listener failed.");
            else if (!strcmp(cb->error, "access_denied")) st = fail(s, "The sign-in was declined in the browser.");
            else if (cb->error[0]) st = fail(s, "The sign-in failed: %s", cb->error);
            else if (!s->reauth && !cb->client_id[0])
                st = fail(s, "OpenAI didn't return a client registration; the sign-in is incomplete. Please try again.");
            else if (s->reauth && cb->client_id[0] && strcmp(cb->client_id, s->prev.client_id) != 0)
                st = fail(s, "OpenAI answered for another app registration; the account was left unchanged.");
            else st = exchange(s, cb, s->reauth ? s->prev.client_id : cb->client_id, redirect, &pkce, nonce);
        }
    }
    oauth_loopback_close(&lb);
    if (cb) {
        SecureZeroMemory(cb, sizeof(*cb));
        free(cb);
    }
    SecureZeroMemory(&pkce, sizeof(pkce));
    if (url.data) SecureZeroMemory(url.data, url.cap);
    vec_free(&url);
    return s->cancel ? (u8)SIGNIN_CANCELLED : st;
}

static DWORD WINAPI signin_thread(void* arg) {
    ChatGptSignIn* s = (ChatGptSignIn*)arg;
    const u8 st = run(s);
    chatgpt_creds_wipe(&s->prev);
    set_state(s, st);
    job_unref(s);
    return 0;
}

ChatGptSignIn* chatgpt_signin_start(u32 account_id, bool force_consent, void (*notify)(), char* err, u32 cap) {
    if (cap) err[0] = 0;
    ChatGptSignIn* s = (ChatGptSignIn*)calloc(1, sizeof(ChatGptSignIn));
    if (!s) {
        str_copy(err, cap, "Out of memory.");
        return nullptr;
    }
    s->notify = notify;
    s->force_consent = force_consent;
    if (account_id && chatgpt_creds_load(account_id, &s->prev) && s->prev.client_id[0]) s->reauth = true;
    if (!chatgpt_host_id(s->host_id, sizeof(s->host_id))) {
        str_copy(err, cap, "Couldn't create this installation's host id (chatgpt.ini).");
        job_free(s);
        return nullptr;
    }
    s->state.store(SIGNIN_WAITING);
    s->refs.store(2);
    HANDLE t = CreateThread(nullptr, 0, signin_thread, s, 0, nullptr);
    if (!t) {
        str_copy(err, cap, "Couldn't start a thread.");
        job_free(s);
        return nullptr;
    }
    CloseHandle(t);
    return s;
}

u8 chatgpt_signin_state(const ChatGptSignIn* s) { return s ? s->state.load() : (u8)SIGNIN_FAILED; }
const char* chatgpt_signin_message(const ChatGptSignIn* s) { return s ? s->msg : ""; }

void chatgpt_signin_identity(const ChatGptSignIn* s, char* email, u32 email_cap, bool* plan) {
    const bool ok = s && s->state.load() == SIGNIN_OK;
    str_copy(email, email_cap, ok ? s->result.email : "");
    if (plan) *plan = ok && chatgpt_plan_granted(s->result.scope);
}

bool chatgpt_signin_save(ChatGptSignIn* s, u32 account_id, char* err, u32 cap) {
    if (!s || s->state.load() != SIGNIN_OK) {
        str_copy(err, cap, "The sign-in hasn't finished.");
        return false;
    }
    const bool ok = chatgpt_creds_save(account_id, &s->result);
    if (!ok) str_copy(err, cap, "Couldn't store the sign-in in Windows Credential Manager.");
    SecureZeroMemory(s->result.id_token, sizeof(s->result.id_token));       // identity / scope stay for the UI
    SecureZeroMemory(s->result.access_token, sizeof(s->result.access_token));
    SecureZeroMemory(s->result.refresh_token, sizeof(s->result.refresh_token));
    return ok;
}

void chatgpt_signin_cancel(ChatGptSignIn* s) {
    if (s) s->cancel = true;
}

void chatgpt_signin_release(ChatGptSignIn* s) {
    if (!s) return;
    s->cancel = true;
    job_unref(s);
}
