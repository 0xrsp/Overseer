// Randomness, SHA-256 and PKCE (RFC 7636); base64url comes from zc/base64.h.
#include "net/oauth.h"
#include <windows.h>
#include <bcrypt.h>
#include <string.h>

bool oauth_random(void* out, u32 n) {
    return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, (PUCHAR)out, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

bool oauth_sha256(const void* data, u32 n, u8 out[32]) {
    return BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)data, n, out, 32));
}

static bool pkce_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
           c == '_' || c == '~';
}

bool oauth_pkce_from_verifier(OAuthPkce* p, const char* verifier) {
    *p = {};
    const size_t n = strlen(verifier);
    if (n < 43 || n >= sizeof(p->verifier)) return false;     // RFC allows 128; 63 is plenty for ours
    for (size_t i = 0; i < n; ++i)
        if (!pkce_char(verifier[i])) return false;
    memcpy(p->verifier, verifier, n);
    u8 hash[32];
    if (!oauth_sha256(verifier, (u32)n, hash)) return false;
    return base64url_encode(p->challenge, sizeof(p->challenge), hash, 32) == 43;
}

bool oauth_pkce_new(OAuthPkce* p) {
    u8 r[32];
    char v[64];
    const bool ok = oauth_random(r, sizeof(r)) && base64url_encode(v, sizeof(v), r, sizeof(r)) == 43 &&
                    oauth_pkce_from_verifier(p, v);
    SecureZeroMemory(r, sizeof(r));
    SecureZeroMemory(v, sizeof(v));
    if (!ok) *p = {};
    return ok;
}

bool oauth_state_new(char* out, u32 cap) {
    u8 r[32];
    return oauth_random(r, sizeof(r)) && base64url_encode(out, cap, r, sizeof(r)) == 43;
}
