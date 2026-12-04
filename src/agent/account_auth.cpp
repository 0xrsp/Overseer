#include "agent/account_auth.h"
#include "core/str.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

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

bool account_auth(const Account* acc, AccountAuth* out, char* err, u32 cap) {
    *out = {};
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
    if (have || acc->provider == PROV_COMPAT) out->ad->auth_headers(have ? key : "", &out->headers);
    free_key(key);
    if (!have && acc->provider != PROV_COMPAT) {
        str_copy(err, cap, "The account has no API key");
        account_auth_free(out);
        return false;
    }
    str_copy(out->base, sizeof(out->base), acc->base_url[0] ? acc->base_url : out->ad->default_base_url);
    for (u32 n = (u32)strlen(out->base); n && out->base[n - 1] == '/';) out->base[--n] = 0;
    return true;
}

bool account_auth_ready(const Account* acc) {
    if (acc->kind != ACCT_API_KEY) return false;
    if (acc->provider == PROV_COMPAT) return true;
    char* key = nullptr;
    u32 len = 0;
    const bool ok = read_key(acc, &key, &len);
    free_key(key);
    return ok;
}
