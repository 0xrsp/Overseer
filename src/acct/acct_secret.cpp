// Account secrets in Windows Credential Manager (accounts.h). Nothing here logs or returns secrets anywhere but the
// caller's buffer; every temporary copy is wiped.
#include "acct/accounts.h"
#include "zc/json.h"
#include "zc/str.h"
#include <windows.h>
#include <wincred.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 PART_SIZE = CRED_MAX_CREDENTIAL_BLOB_SIZE;      // 2560 bytes per credential
constexpr u32 PART_MAX = ACCT_SECRET_MAX / PART_SIZE;
constexpr DWORD STORE_LOCK_WAIT_MS = 10000;
char s_prefix[64] = "multi-acc-ade/";

// Credential Manager loses writes and deletes made at the same time from different processes: a CredWriteW that
// succeeded (and reads back) can be gone a moment later. Every call of ours, from any instance or test run, goes
// through one per-user lock. On a timeout the call goes ahead unlocked rather than failing.
struct StoreLock {
    HANDLE m = nullptr;
    StoreLock() {
        m = CreateMutexW(nullptr, FALSE, L"Local\\multi-acc-ade-credstore");
        if (!m) return;
        const DWORD w = WaitForSingleObject(m, STORE_LOCK_WAIT_MS);
        if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) {
            CloseHandle(m);
            m = nullptr;
        }
    }
    ~StoreLock() {
        if (!m) return;
        ReleaseMutex(m);
        CloseHandle(m);
    }
};
}  // namespace

static_assert(ACCT_SECRET_MAX % CRED_MAX_CREDENTIAL_BLOB_SIZE == 0, "secret size is a whole number of parts");

void acct_set_cred_prefix(const char* prefix) { str_copy(s_prefix, sizeof(s_prefix), prefix && prefix[0] ? prefix : "multi-acc-ade/"); }
const char* acct_cred_prefix() { return s_prefix; }

// "<prefix>acct/<id>" for part 0, "<prefix>acct/<id>/<n>" (n = 2..) for the others.
static bool target(u32 id, u32 part, wchar_t* out, u32 cap) {
    char t[160];
    const int n = part ? snprintf(t, sizeof(t), "%sacct/%u/%u", s_prefix, id, part + 1) : snprintf(t, sizeof(t), "%sacct/%u", s_prefix, id);
    return id && n > 0 && n < (int)sizeof(t) && wide_from_utf8_trunc(out, cap, t) > 0;
}

static bool delete_part(u32 id, u32 part) {
    wchar_t t[160];
    if (!target(id, part, t, ARRAY_COUNT(t))) return false;
    return CredDeleteW(t, CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
}

bool acct_secret_set(u32 id, const char* secret, u32 len) {
    if (!id || len > ACCT_SECRET_MAX) return false;
    StoreLock lock;
    const u32 parts = len ? (len + PART_SIZE - 1) / PART_SIZE : 1;
    for (u32 p = 0; p < parts; ++p) {
        wchar_t t[160];
        if (!target(id, p, t, ARRAY_COUNT(t))) return false;
        const u32 off = p * PART_SIZE, n = len - off < PART_SIZE ? len - off : PART_SIZE;
        CREDENTIALW c = {};
        c.Type = CRED_TYPE_GENERIC;
        c.TargetName = t;
        c.CredentialBlobSize = n;
        c.CredentialBlob = (LPBYTE)(secret + off);
        c.Persist = CRED_PERSIST_LOCAL_MACHINE;
        c.UserName = (LPWSTR)L"multi-acc-ade";
        if (!CredWriteW(&c, 0)) return false;
    }
    for (u32 p = parts; p < PART_MAX; ++p) delete_part(id, p);     // a shorter secret than before
    return true;
}

bool acct_secret_get(u32 id, char* out, u32 cap, u32* len) {
    if (len) *len = 0;
    if (!cap) return false;
    out[0] = 0;
    StoreLock lock;
    u32 total = 0;
    for (u32 p = 0; p < PART_MAX; ++p) {
        wchar_t t[160];
        PCREDENTIALW c = nullptr;
        if (!target(id, p, t, ARRAY_COUNT(t)) || !CredReadW(t, CRED_TYPE_GENERIC, 0, &c)) {
            if (p == 0) return false;
            break;
        }
        const u32 n = c->CredentialBlobSize;
        const bool fits = (u64)total + n + 1 <= cap;
        if (fits && n) memcpy(out + total, c->CredentialBlob, n);
        if (c->CredentialBlob && n) SecureZeroMemory(c->CredentialBlob, n);
        CredFree(c);
        if (!fits) {
            SecureZeroMemory(out, cap);
            return false;
        }
        total += n;
        if (n < PART_SIZE) break;
    }
    out[total] = 0;
    if (len) *len = total;
    return true;
}

bool acct_secret_delete(u32 id) {
    StoreLock lock;
    bool ok = true;
    for (u32 p = 0; p < PART_MAX; ++p) ok = delete_part(id, p) && ok;
    return ok;
}

u32 acct_secret_purge(const char* prefix, bool (*drop)(const char* target, void* user), void* user) {
    const size_t n = prefix ? strlen(prefix) : 0;
    if (!n || prefix[n - 1] != '/') return 0;
    char f8[160];
    wchar_t filter[160];
    if (snprintf(f8, sizeof(f8), "%s*", prefix) >= (int)sizeof(f8) || !wide_from_utf8_trunc(filter, ARRAY_COUNT(filter), f8)) return 0;
    StoreLock lock;
    DWORD count = 0;
    PCREDENTIALW* creds = nullptr;
    if (!CredEnumerateW(filter, 0, &count, &creds)) return 0;
    u32 gone = 0;
    for (DWORD i = 0; i < count; ++i) {
        const CREDENTIALW* c = creds[i];
        char t8[512];
        if (c->Type != CRED_TYPE_GENERIC || !c->TargetName || !utf8_from_wide_trunc(t8, sizeof(t8), c->TargetName)) continue;
        if (strncmp(t8, prefix, n) || (drop && !drop(t8, user))) continue;
        if (CredDeleteW(c->TargetName, CRED_TYPE_GENERIC, 0)) ++gone;
    }
    CredFree(creds);
    return gone;
}

// ---- Sign in with ChatGPT blob ----

bool acct_chatgpt_set(u32 id, const ChatGptTokens* tok) {
    Vec<char> buf = {};
    if (!vec_reserve(&buf, ACCT_SECRET_MAX + 1024)) return false;      // no regrowth: no stray copies left behind
    JsonWriter w;
    jw_init(&w, &buf);
    jw_obj_begin(&w);
    jw_key(&w, "access_token");
    jw_str(&w, tok->access_token);
    jw_key(&w, "refresh_token");
    jw_str(&w, tok->refresh_token);
    jw_key(&w, "expires_at");
    jw_u64(&w, tok->expires_at);
    jw_key(&w, "account_id");
    jw_str(&w, tok->account_id);
    jw_obj_end(&w);
    const bool ok = buf.count <= ACCT_SECRET_MAX && acct_secret_set(id, buf.data, buf.count);
    SecureZeroMemory(buf.data, buf.cap);
    vec_free(&buf);
    return ok;
}

bool acct_chatgpt_get(u32 id, ChatGptTokens* tok) {
    memset(tok, 0, sizeof(*tok));
    char* raw = (char*)malloc(ACCT_SECRET_MAX + 1);
    if (!raw) return false;
    u32 len = 0;
    bool ok = acct_secret_get(id, raw, ACCT_SECRET_MAX + 1, &len);
    JsonDoc d = {};
    if (ok) ok = vec_reserve(&d.nodes, 64) && vec_reserve(&d.strs, len + 64) && json_parse(&d, raw, len) && json_kind(&d, 0) == JSON_OBJECT;
    if (ok) {
        str_copy(tok->access_token, sizeof(tok->access_token), json_str(&d, json_get(&d, 0, "access_token")));
        str_copy(tok->refresh_token, sizeof(tok->refresh_token), json_str(&d, json_get(&d, 0, "refresh_token")));
        str_copy(tok->account_id, sizeof(tok->account_id), json_str(&d, json_get(&d, 0, "account_id")));
        json_u64(&d, json_get(&d, 0, "expires_at"), &tok->expires_at);
    }
    if (d.strs.data) SecureZeroMemory(d.strs.data, d.strs.cap);
    json_free(&d);
    SecureZeroMemory(raw, ACCT_SECRET_MAX + 1);
    free(raw);
    return ok;
}
