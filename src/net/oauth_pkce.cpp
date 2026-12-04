// Randomness, SHA-256, base64url and PKCE (RFC 7636).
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

static const char B64URL[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

u32 base64url_encode(char* out, u32 cap, const void* data, u32 n) {
    if (!cap) return 0;
    const u64 need = ((u64)n * 4 + 2) / 3;
    if (need + 1 > cap) {
        out[0] = 0;
        return 0;
    }
    const u8* p = (const u8*)data;
    u32 o = 0;
    u32 i = 0;
    for (; i + 3 <= n; i += 3) {
        const u32 v = (u32)p[i] << 16 | (u32)p[i + 1] << 8 | p[i + 2];
        out[o++] = B64URL[v >> 18];
        out[o++] = B64URL[(v >> 12) & 63];
        out[o++] = B64URL[(v >> 6) & 63];
        out[o++] = B64URL[v & 63];
    }
    if (n - i == 1) {
        const u32 v = (u32)p[i] << 16;
        out[o++] = B64URL[v >> 18];
        out[o++] = B64URL[(v >> 12) & 63];
    } else if (n - i == 2) {
        const u32 v = (u32)p[i] << 16 | (u32)p[i + 1] << 8;
        out[o++] = B64URL[v >> 18];
        out[o++] = B64URL[(v >> 12) & 63];
        out[o++] = B64URL[(v >> 6) & 63];
    }
    out[o] = 0;
    return o;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

u32 base64url_decode(void* out, u32 cap, const char* s, u32 len) {
    while (len && s[len - 1] == '=') --len;
    if (len % 4 == 1) return ~0u;
    u8* o = (u8*)out;
    u32 n = 0, acc = 0, bits = 0;
    for (u32 i = 0; i < len; ++i) {
        const int v = b64_val(s[i]);
        if (v < 0) return ~0u;
        acc = acc << 6 | (u32)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return ~0u;
            o[n++] = (u8)(acc >> bits);
        }
    }
    return n;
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
