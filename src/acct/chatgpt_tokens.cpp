// Sign in with ChatGPT: token endpoint, discovery, refresh (serialized per account across threads and processes)
// and sign-out with revocation.
#include "acct/accounts.h"
#include "acct/chatgpt_internal.h"
#include "core/json.h"
#include "core/str.h"
#include "net/url.h"
#include "project/paths.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 TOKEN_REPLY_MAX = 1024 * 1024;
constexpr u32 LOCK_WAIT_MS = 90000;
}  // namespace

void chatgpt_token_reply_free(ChatGptTokenReply* r) {
    oauth_tokens_free(&r->tok);
    *r = {};
}

// Discovered endpoints get the refresh token (revocation): https only, or plain loopback when the issuer itself is a
// loopback test server.
static bool url_ok(const char* u) {
    const char* loopback = "http://127.0.0.1:";
    return str_starts_with(u, "https://") || (str_starts_with(chatgpt_issuer(), loopback) && str_starts_with(u, loopback));
}

// Blocking request with a bounded body; body_out is NUL-terminated.
static bool request(const char* method, const char* url, const char* headers, const char* body, u32 body_len,
                    Vec<char>* body_out, HttpResult* res, const volatile bool* cancel) {
    HttpRequest req = {};
    req.method = method;
    req.url = url;
    req.headers = headers;
    req.body = body;
    req.body_len = body_len;
    req.connect_timeout_ms = 30000;
    req.idle_timeout_ms = 60000;
    req.max_response_bytes = TOKEN_REPLY_MAX;
    return http_request_sync(&req, body_out, res, cancel);
}

static void wipe_vec(Vec<char>* v) {
    if (v->data) SecureZeroMemory(v->data, v->cap);
    vec_free(v);
}

bool chatgpt_token_post(const OAuthField* fields, u32 count, ChatGptTokenReply* out, const volatile bool* cancel) {
    chatgpt_token_reply_free(out);
    Vec<char> form = {};
    bool ok = vec_reserve(&form, 32 * 1024);
    for (u32 i = 0; ok && i < count; ++i)
        if (fields[i].value) ok = url_form_add(&form, fields[i].name, fields[i].value);
    if (!ok) {
        wipe_vec(&form);
        str_copy(out->tok.error, sizeof(out->tok.error), "out of memory");
        return false;
    }
    char url[600];
    snprintf(url, sizeof(url), "%s/api/accounts/oauth/token", chatgpt_issuer());
    Vec<char> body = {};
    const bool got = request("POST", url, "Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n",
                             form.data, form.count, &body, &out->http, cancel);
    wipe_vec(&form);
    bool result = false;
    if (!got || !out->http.status) {
        snprintf(out->tok.error, sizeof(out->tok.error), "token request failed: %s",
                 out->http.cancelled ? "cancelled" : out->http.error[0] ? out->http.error : "no response");
    } else {
        const bool parsed = oauth_tokens_parse(body.data ? body.data : "", body.count, &out->tok);
        JsonDoc d = {};
        if (body.count && json_parse(&d, body.data, body.count) && json_kind(&d, 0) == JSON_OBJECT) {
            str_copy(out->scope, sizeof(out->scope), json_str(&d, json_get(&d, 0, "scope")));
            u64 e = 0;
            const u64 now = chatgpt_unix_now();
            // Only an absolute time near now is believed (the field's unit isn't documented further).
            if (json_u64(&d, json_get(&d, 0, "earliest_refresh_at"), &e) && e + 86400 > now && e < now + 86400)
                out->earliest_refresh_at = e;
        }
        if (d.strs.data) SecureZeroMemory(d.strs.data, d.strs.cap);
        json_free(&d);
        if (out->http.status >= 200 && out->http.status < 300) {
            result = parsed;
        } else {
            if (!out->tok.error[0] || !strcmp(out->tok.error, "no access_token in response") ||
                !strcmp(out->tok.error, "invalid token response"))
                snprintf(out->tok.error, sizeof(out->tok.error), "HTTP %u", out->http.status);
            OAuthTokens keep = {};
            memcpy(keep.error, out->tok.error, sizeof(keep.error));
            memcpy(keep.error_description, out->tok.error_description, sizeof(keep.error_description));
            oauth_tokens_free(&out->tok);
            out->tok = keep;
        }
    }
    wipe_vec(&body);
    return result;
}

bool chatgpt_discover(ChatGptDiscovery* out, char* err, u32 cap, const volatile bool* cancel) {
    *out = {};
    char url[600];
    snprintf(url, sizeof(url), "%s/.well-known/openid-configuration", chatgpt_issuer());
    Vec<char> body = {};
    HttpResult res = {};
    const bool got = request("GET", url, "Accept: application/json\r\n", nullptr, 0, &body, &res, cancel);
    bool ok = false;
    JsonDoc d = {};
    if (!got || res.status != 200) {
        snprintf(err, cap, "OpenID discovery failed (%s)", res.status ? "unexpected HTTP status" : res.error[0] ? res.error : "no response");
    } else if (!json_parse(&d, body.data, body.count) || json_kind(&d, 0) != JSON_OBJECT) {
        str_copy(err, cap, "OpenID discovery: malformed document");
    } else {
        str_copy(out->jwks_uri, sizeof(out->jwks_uri), json_str(&d, json_get(&d, 0, "jwks_uri")));
        str_copy(out->revocation_endpoint, sizeof(out->revocation_endpoint), json_str(&d, json_get(&d, 0, "revocation_endpoint")));
        if (!url_ok(out->jwks_uri)) out->jwks_uri[0] = 0;
        if (!url_ok(out->revocation_endpoint)) out->revocation_endpoint[0] = 0;
        ok = out->jwks_uri[0] || out->revocation_endpoint[0];
        if (!ok) str_copy(err, cap, "OpenID discovery: no usable endpoints");
    }
    json_free(&d);
    vec_free(&body);
    return ok;
}

// ---- per-account lock (threads and processes) ----

static HANDLE lock_account(u32 account_id) {
    const char* prefix = acct_cred_prefix();
    wchar_t name[128];
    swprintf(name, 128, L"Local\\multi-acc-ade-chatgpt-%016llx-%u", (unsigned long long)hash_fnv1a64(prefix, (u32)strlen(prefix)),
             account_id);
    HANDLE m = CreateMutexW(nullptr, FALSE, name);
    if (!m) return nullptr;
    const DWORD w = WaitForSingleObject(m, LOCK_WAIT_MS);
    if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) {
        CloseHandle(m);
        return nullptr;
    }
    return m;
}

static void unlock_account(HANDLE m) {
    if (!m) return;
    ReleaseMutex(m);
    CloseHandle(m);
}

// ---- refresh ----

static bool unusable_refresh(const char* code) {
    static const char* const CODES[] = { "invalid_grant", "invalid_refresh_token", "token_expired", "refresh_token_expired",
                                         "refresh_token_invalidated", "refresh_token_reused" };
    for (const char* c : CODES)
        if (!strcmp(code, c)) return true;
    return false;
}

static void clear_session(ChatGptCreds* c) {
    SecureZeroMemory(c->id_token, sizeof(c->id_token));
    SecureZeroMemory(c->access_token, sizeof(c->access_token));
    SecureZeroMemory(c->refresh_token, sizeof(c->refresh_token));
    c->scope[0] = 0;
    c->expires_at = c->earliest_refresh_at = 0;
    c->saved_at = chatgpt_unix_now();
}

// Refreshes `c` in place and persists it. Called with the account lock held.
static u8 refresh(u32 account_id, ChatGptCreds* c, char* err, u32 cap) {
    if (!c->refresh_token[0] || !c->client_id[0]) {
        str_copy(err, cap, "The ChatGPT sign-in can't be renewed: sign in again in the account manager.");
        return CGT_NEED_SIGNIN;
    }
    const OAuthField f[] = {
        { "grant_type", "refresh_token" },
        { "client_id", c->client_id },
        { "refresh_token", c->refresh_token },
        { "resource", CHATGPT_RESOURCE },
    };
    ChatGptTokenReply* r = (ChatGptTokenReply*)calloc(1, sizeof(ChatGptTokenReply));
    if (!r) {
        str_copy(err, cap, "Out of memory");
        return CGT_ERROR;
    }
    u8 result = CGT_OK;
    if (chatgpt_token_post(f, ARRAY_COUNT(f), r, nullptr)) {
        const u64 now = chatgpt_unix_now();
        str_copy(c->access_token, sizeof(c->access_token), r->tok.access_token);
        if (r->tok.refresh_token) str_copy(c->refresh_token, sizeof(c->refresh_token), r->tok.refresh_token);
        if (r->tok.id_token) str_copy(c->id_token, sizeof(c->id_token), r->tok.id_token);
        if (r->scope[0]) str_copy(c->scope, sizeof(c->scope), r->scope);
        c->expires_at = now + (r->tok.expires_in ? r->tok.expires_in : 3600);
        c->earliest_refresh_at = r->earliest_refresh_at;
        c->saved_at = now;
        if (strlen(r->tok.access_token) >= sizeof(c->access_token) ||
            (r->tok.refresh_token && strlen(r->tok.refresh_token) >= sizeof(c->refresh_token))) {
            str_copy(err, cap, "The renewed ChatGPT token is too large to store.");
            result = CGT_ERROR;
        } else if (!chatgpt_creds_save(account_id, c)) {
            str_copy(err, cap, "The renewed ChatGPT token couldn't be stored in Windows Credential Manager.");
            result = CGT_ERROR;
        }
    } else if (unusable_refresh(r->tok.error)) {
        clear_session(c);
        chatgpt_creds_save(account_id, c);
        str_copy(err, cap, "The ChatGPT sign-in has expired or was disconnected: sign in again in the account manager.");
        result = CGT_NEED_SIGNIN;
    } else if (!strcmp(r->tok.error, "invalid_client")) {
        str_copy(err, cap, "OpenAI rejected this app's registration for the account (invalid_client): sign in again.");
        result = CGT_NEED_SIGNIN;
    } else {
        snprintf(err, cap, "Couldn't renew the ChatGPT sign-in: %s", r->tok.error);
        result = CGT_ERROR;
    }
    chatgpt_token_reply_free(r);
    free(r);
    return result;
}

u8 chatgpt_tokens_fresh(u32 account_id, ChatGptCreds* out, bool force, const char* rejected, char* err, u32 err_cap) {
    if (err_cap) err[0] = 0;
    if (!chatgpt_creds_load(account_id, out) || !chatgpt_has_tokens(out)) {
        chatgpt_creds_wipe(out);
        str_copy(err, err_cap, "Signed out of ChatGPT: sign in in the account manager.");
        return CGT_SIGNED_OUT;
    }
    if (!chatgpt_plan_granted(out->scope)) {
        chatgpt_creds_wipe(out);
        str_copy(err, err_cap, "ChatGPT plan usage isn't enabled for this account: enable it in the account manager, or use an "
                               "API key.");
        return CGT_SIGNED_OUT;
    }
    const bool want = force || rejected;
    if (!want && out->access_token[0] && !chatgpt_needs_refresh(chatgpt_unix_now(), out->expires_at, out->earliest_refresh_at, false))
        return CGT_OK;

    HANDLE m = lock_account(account_id);
    if (!m) {
        chatgpt_creds_wipe(out);
        str_copy(err, err_cap, "Timed out waiting for another ChatGPT token renewal.");
        return CGT_ERROR;
    }
    u8 result = CGT_OK;
    // Re-read under the lock: another thread / process may have refreshed meanwhile.
    if (!chatgpt_creds_load(account_id, out) || !chatgpt_has_tokens(out)) {
        str_copy(err, err_cap, "Signed out of ChatGPT: sign in in the account manager.");
        result = CGT_SIGNED_OUT;
    } else if (rejected && out->access_token[0] && strcmp(out->access_token, rejected) != 0) {
        result = CGT_OK;                // already replaced by someone else
    } else if (!want && out->access_token[0] &&
               !chatgpt_needs_refresh(chatgpt_unix_now(), out->expires_at, out->earliest_refresh_at, false)) {
        result = CGT_OK;
    } else {
        result = refresh(account_id, out, err, err_cap);
        // A temporary failure while the old token still works: use it (the next request tries again).
        if (result == CGT_ERROR && !want && out->access_token[0] && chatgpt_unix_now() + 30 < out->expires_at) {
            err[0] = 0;
            result = CGT_OK;
        }
    }
    unlock_account(m);
    if (result != CGT_OK) chatgpt_creds_wipe(out);
    return result;
}

// ---- sign-out ----

static bool revoke(const ChatGptCreds* c, char* msg, u32 cap) {
    ChatGptDiscovery disc;
    if (!chatgpt_discover(&disc, msg, cap, nullptr)) return false;
    if (!disc.revocation_endpoint[0]) {
        str_copy(msg, cap, "OpenAI's sign-in service lists no revocation endpoint");
        return false;
    }
    Vec<char> form = {};
    bool ok = vec_reserve(&form, 8192) && url_form_add(&form, "token", c->refresh_token) &&
              url_form_add(&form, "token_type_hint", "refresh_token") && url_form_add(&form, "client_id", c->client_id);
    bool done = false;
    for (u32 attempt = 0; ok && attempt < 3 && !done; ++attempt) {
        if (attempt) Sleep(1000u << attempt);
        Vec<char> body = {};
        HttpResult res = {};
        request("POST", disc.revocation_endpoint, "Content-Type: application/x-www-form-urlencoded\r\n", form.data, form.count,
                &body, &res, nullptr);
        vec_free(&body);
        if (res.status == 200) {
            done = true;
        } else if (res.status && res.status < 500) {
            snprintf(msg, cap, "OpenAI refused the revocation (HTTP %u)", res.status);
            break;
        } else {
            snprintf(msg, cap, "Couldn't reach OpenAI to end the session (%s)", res.status ? "server error" : res.error[0] ? res.error : "no response");
        }
    }
    wipe_vec(&form);
    return done;
}

bool chatgpt_sign_out(u32 account_id, char* msg, u32 cap) {
    if (cap) msg[0] = 0;
    ChatGptCreds* c = (ChatGptCreds*)calloc(1, sizeof(ChatGptCreds));
    if (!c) {
        str_copy(msg, cap, "Out of memory");
        return false;
    }
    HANDLE m = lock_account(account_id);
    bool confirmed = true;
    if (chatgpt_creds_load(account_id, c)) {
        if (c->refresh_token[0] && c->client_id[0]) {
            char why[256] = "";
            confirmed = revoke(c, why, sizeof(why));
            if (!confirmed)
                snprintf(msg, cap, "Signed out here, but OpenAI didn't confirm ending the session (%s). You can disconnect the app "
                                   "in ChatGPT Settings > Security and login.", why);
        }
        clear_session(c);
        if (!chatgpt_creds_save(account_id, c)) {
            acct_secret_delete(account_id);     // never leave tokens behind
            str_copy(c->client_id, sizeof(c->client_id), "");
        }
    }
    unlock_account(m);
    chatgpt_creds_wipe(c);
    free(c);
    if (confirmed && cap) str_copy(msg, cap, "Signed out.");
    return confirmed;
}
