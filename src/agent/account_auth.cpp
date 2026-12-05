#include "agent/account_auth.h"
#include "acct/chatgpt.h"
#include "core/str.h"
#include "llm/openai_chatgpt.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

// After a 401 on a ChatGPT account: forces one token refresh (unless another thread already replaced the rejected
// token) and fills `out` anew. True when the request should be retried once with `out`. (To be declared in
// account_auth.h; the loop calls it on HTTP 401 for ACCT_CHATGPT, at most once per request.)
bool account_auth_unauthorized(const Account* acc, const AccountAuth* used, AccountAuth* out, char* err, u32 cap);

// Header blocks are reserved up front: a regrowing Vec would free copies of the secret without wiping them.
constexpr u32 HEADERS_RESERVE = ACCT_SECRET_MAX + 1024;

static void wipe_free(Vec<char>* v) {
    if (v->data) SecureZeroMemory(v->data, v->cap);
    vec_free(v);
}

void account_auth_free(AccountAuth* a) {
    wipe_free(&a->headers);
    *a = {};
}

static bool read_key(const Account* acc, char** key, u32* len) {
    *key = (char*)calloc(1, ACCT_SECRET_MAX);
    *len = 0;
    return *key && acct_secret_get(acc->id, *key, ACCT_SECRET_MAX, len) && *len;
}

static void free_key(char* key) {
    if (!key) return;
    SecureZeroMemory(key, ACCT_SECRET_MAX);
    free(key);
}

// Sign in with ChatGPT: a fresh access token (refreshed when near expiry) on the public Responses endpoint.
static bool chatgpt_auth(const Account* acc, bool force, const char* rejected, AccountAuth* out, char* err, u32 cap) {
    ChatGptCreds* c = (ChatGptCreds*)malloc(sizeof(ChatGptCreds));
    if (!c) {
        str_copy(err, cap, "Out of memory");
        return false;
    }
    const bool ok = chatgpt_tokens_fresh(acc->id, c, force, rejected, err, cap) == CGT_OK;
    if (ok) {
        out->ad = openai_chatgpt_adapter();
        vec_reserve(&out->headers, HEADERS_RESERVE);
        out->ad->auth_headers(c->access_token, &out->headers);
        provider_base_url(out->ad, chatgpt_api_base(), out->base, sizeof(out->base));
    }
    chatgpt_creds_wipe(c);
    free(c);
    return ok;
}

bool account_auth(const Account* acc, AccountAuth* out, char* err, u32 cap) {
    *out = {};
    if (acc->kind == ACCT_CHATGPT) return chatgpt_auth(acc, false, nullptr, out, err, cap);
    if (acc->kind != ACCT_API_KEY) {
        str_copy(err, cap, "This kind of account isn't supported by the native loop yet");
        return false;
    }
    out->ad = provider_adapter(acc->provider);
    if (!out->ad) {
        str_copy(err, cap, "No adapter for this account's provider");
        return false;
    }
    char* key = nullptr;
    u32 klen = 0;
    const bool have = read_key(acc, &key, &klen);
    if (have || acc->provider == PROV_COMPAT) {
        vec_reserve(&out->headers, HEADERS_RESERVE);
        out->ad->auth_headers(have ? key : "", &out->headers);
    }
    free_key(key);
    if (!have && acc->provider != PROV_COMPAT) {
        str_copy(err, cap, "The account has no API key");
        account_auth_free(out);
        return false;
    }
    if (!provider_base_url(out->ad, acc->base_url, out->base, sizeof(out->base))) {
        str_copy(err, cap, "The base URL is too long");
        account_auth_free(out);
        return false;
    }
    return true;
}

// The bearer token inside "Authorization: Bearer <t>\r\n" of a header block (copied into a wiped buffer).
static bool bearer_of(const Vec<char>* headers, char* out, u32 cap) {
    out[0] = 0;
    if (!headers->data) return false;
    const char* tag = "Authorization: Bearer ";
    const u32 tl = (u32)strlen(tag);
    for (u32 i = 0; i + tl <= headers->count; ++i) {
        if ((i && headers->data[i - 1] != '\n') || memcmp(headers->data + i, tag, tl) != 0) continue;
        u32 n = 0;
        for (u32 j = i + tl; j < headers->count && headers->data[j] != '\r' && headers->data[j] != '\n' && n + 1 < cap; ++j)
            out[n++] = headers->data[j];
        out[n] = 0;
        return n > 0;
    }
    return false;
}

bool account_auth_unauthorized(const Account* acc, const AccountAuth* used, AccountAuth* out, char* err, u32 cap) {
    *out = {};
    if (acc->kind != ACCT_CHATGPT) {
        str_copy(err, cap, "The provider rejected the credentials (401)");
        return false;
    }
    constexpr u32 TOKEN_CAP = sizeof(ChatGptCreds::access_token);
    char* rejected = (char*)calloc(1, TOKEN_CAP);
    if (!rejected) {
        str_copy(err, cap, "Out of memory");
        return false;
    }
    const bool have = used && bearer_of(&used->headers, rejected, TOKEN_CAP);
    const bool ok = chatgpt_auth(acc, !have, have ? rejected : nullptr, out, err, cap);
    SecureZeroMemory(rejected, TOKEN_CAP);
    free(rejected);
    return ok;
}

bool account_auth_ready(const Account* acc) {
    if (acc->kind == ACCT_CHATGPT) {
        ChatGptStatus st;
        return chatgpt_status(acc->id, &st) && st.signed_in && st.plan;
    }
    if (acc->kind != ACCT_API_KEY) return false;
    if (acc->provider == PROV_COMPAT) return true;
    char* key = nullptr;
    u32 len = 0;
    const bool ok = read_key(acc, &key, &len);
    free_key(key);
    return ok;
}
