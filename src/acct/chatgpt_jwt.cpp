// Sign in with ChatGPT: ID token validation (OpenID Connect Core 3.1.3.7): RS256 signature against the issuer's
// JWKS through BCrypt, then iss / aud / exp / nonce. Other algorithms (none, HS*) are refused.
#include "acct/chatgpt_internal.h"
#include "core/json.h"
#include "core/str.h"
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 JWT_MAX = 16 * 1024;
constexpr u32 RSA_MAX_BYTES = 1024;     // 8192-bit keys
constexpr u64 CLOCK_SKEW_S = 300;

struct Jwt {
    const char* signed_part;    // header.payload
    u32 signed_len;
    Vec<char> header, payload;  // decoded JSON
    u8 sig[RSA_MAX_BYTES];
    u32 sig_len;
};
}  // namespace

static bool decode_part(const char* s, u32 len, Vec<char>* out) {
    if (!len || len > JWT_MAX || !vec_reserve(out, len + 1)) return false;
    const u32 n = base64url_decode(out->data, out->cap, s, len);
    if (n == ~0u) return false;
    out->count = n;
    out->data[n] = 0;
    return true;
}

static bool jwt_split(const char* jwt, Jwt* j) {
    const u32 len = jwt ? (u32)strlen(jwt) : 0;
    if (!len || len > JWT_MAX) return false;
    const char* d1 = strchr(jwt, '.');
    const char* d2 = d1 ? strchr(d1 + 1, '.') : nullptr;
    if (!d1 || !d2 || strchr(d2 + 1, '.')) return false;
    j->signed_part = jwt;
    j->signed_len = (u32)(d2 - jwt);
    if (!decode_part(jwt, (u32)(d1 - jwt), &j->header) || !decode_part(d1 + 1, (u32)(d2 - d1 - 1), &j->payload)) return false;
    const u32 slen = (u32)strlen(d2 + 1);
    const u32 n = slen ? base64url_decode(j->sig, sizeof(j->sig), d2 + 1, slen) : ~0u;
    if (n == ~0u || !n) return false;
    j->sig_len = n;
    return true;
}

static void jwt_free(Jwt* j) {
    if (j->payload.data) SecureZeroMemory(j->payload.data, j->payload.cap);
    vec_free(&j->header);
    vec_free(&j->payload);
}

bool chatgpt_jwt_payload(const char* jwt, Vec<char>* json_out) {
    Jwt* j = (Jwt*)calloc(1, sizeof(Jwt));
    if (!j) return false;
    const bool ok = jwt_split(jwt, j) && vec_append(json_out, j->payload.data, j->payload.count + 1);
    if (ok) --json_out->count;
    jwt_free(j);
    free(j);
    return ok;
}

// Verifies an RS256 signature with the JWK's modulus / exponent (base64url, big-endian).
static bool rsa_verify(const char* n64, const char* e64, const u8 hash[32], const u8* sig, u32 sig_len) {
    u8 n[RSA_MAX_BYTES], e[16];
    const u32 nl = base64url_decode(n, sizeof(n), n64, (u32)strlen(n64));
    const u32 el = base64url_decode(e, sizeof(e), e64, (u32)strlen(e64));
    if (nl == ~0u || el == ~0u || nl < 256 || !el) return false;      // at least 2048-bit
    u8 blob[sizeof(BCRYPT_RSAKEY_BLOB) + sizeof(e) + sizeof(n)];
    BCRYPT_RSAKEY_BLOB* h = (BCRYPT_RSAKEY_BLOB*)blob;
    *h = {};
    h->Magic = BCRYPT_RSAPUBLIC_MAGIC;
    h->BitLength = nl * 8;
    h->cbPublicExp = el;
    h->cbModulus = nl;
    memcpy(blob + sizeof(*h), e, el);
    memcpy(blob + sizeof(*h) + el, n, nl);
    BCRYPT_KEY_HANDLE key = nullptr;
    if (BCryptImportKeyPair(BCRYPT_RSA_ALG_HANDLE, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key, blob, (ULONG)(sizeof(*h) + el + nl), 0) != 0)
        return false;
    BCRYPT_PKCS1_PADDING_INFO pad = { BCRYPT_SHA256_ALGORITHM };
    const bool ok = BCryptVerifySignature(key, &pad, (PUCHAR)hash, 32, (PUCHAR)sig, sig_len, BCRYPT_PAD_PKCS1) == 0;
    BCryptDestroyKey(key);
    return ok;
}

static bool aud_has(const JsonDoc* d, u32 aud, const char* client_id) {
    if (json_kind(d, aud) == JSON_STRING) return !strcmp(json_str(d, aud), client_id);
    if (json_kind(d, aud) != JSON_ARRAY) return false;
    for (u32 i = json_node(d, aud)->first; i != JSON_NONE; i = d->nodes.data[i].next)
        if (json_kind(d, i) == JSON_STRING && !strcmp(json_str(d, i), client_id)) return true;
    return false;
}

static bool check_signature(const Jwt* j, const char* jwks, u32 jwks_len, char* err, u32 cap) {
    JsonDoc hd = {}, kd = {};
    bool ok = false;
    if (!json_parse(&hd, j->header.data, j->header.count) || json_kind(&hd, 0) != JSON_OBJECT) {
        str_copy(err, cap, "ID token: malformed header");
    } else if (strcmp(json_str(&hd, json_get(&hd, 0, "alg")), "RS256") != 0) {
        str_copy(err, cap, "ID token: unexpected signing algorithm");
    } else if (!jwks || !json_parse(&kd, jwks, jwks_len) || json_kind(&kd, json_get(&kd, 0, "keys")) != JSON_ARRAY) {
        str_copy(err, cap, "ID token: malformed key set");
    } else {
        u8 hash[32];
        const char* kid = json_str(&hd, json_get(&hd, 0, "kid"));
        if (oauth_sha256(j->signed_part, j->signed_len, hash)) {
            const u32 keys = json_get(&kd, 0, "keys");
            for (u32 k = json_node(&kd, keys)->first; k != JSON_NONE && !ok; k = kd.nodes.data[k].next) {
                if (strcmp(json_str(&kd, json_get(&kd, k, "kty")), "RSA") != 0) continue;
                if (kid[0] && strcmp(json_str(&kd, json_get(&kd, k, "kid")), kid) != 0) continue;
                const char* use = json_str(&kd, json_get(&kd, k, "use"));
                if (use[0] && strcmp(use, "sig") != 0) continue;
                ok = rsa_verify(json_str(&kd, json_get(&kd, k, "n")), json_str(&kd, json_get(&kd, k, "e")), hash, j->sig, j->sig_len);
            }
        }
        if (!ok) str_copy(err, cap, "ID token: signature check failed");
    }
    json_free(&hd);
    json_free(&kd);
    return ok;
}

bool chatgpt_id_token_verify(const char* jwt, const char* jwks, u32 jwks_len, const char* issuer, const char* client_id,
                             const char* nonce, u64 now, ChatGptIdentity* out, char* err, u32 cap) {
    *out = {};
    Jwt* j = (Jwt*)calloc(1, sizeof(Jwt));
    if (!j) {
        str_copy(err, cap, "Out of memory");
        return false;
    }
    bool ok = false;
    JsonDoc pd = {};
    if (!jwt_split(jwt, j)) {
        str_copy(err, cap, "ID token: malformed");
    } else if (check_signature(j, jwks, jwks_len, err, cap)) {
        u64 exp = 0;
        if (!json_parse(&pd, j->payload.data, j->payload.count) || json_kind(&pd, 0) != JSON_OBJECT) {
            str_copy(err, cap, "ID token: malformed claims");
        } else if (strcmp(json_str(&pd, json_get(&pd, 0, "iss")), issuer) != 0) {
            str_copy(err, cap, "ID token: wrong issuer");
        } else if (!aud_has(&pd, json_get(&pd, 0, "aud"), client_id)) {
            str_copy(err, cap, "ID token: issued for another client");
        } else if (!json_u64(&pd, json_get(&pd, 0, "exp"), &exp) || exp + CLOCK_SKEW_S < now) {
            str_copy(err, cap, "ID token: expired (is the system clock right?)");
        } else if (!nonce || strcmp(json_str(&pd, json_get(&pd, 0, "nonce")), nonce) != 0) {
            str_copy(err, cap, "ID token: nonce mismatch");
        } else if (!json_str(&pd, json_get(&pd, 0, "sub"))[0]) {
            str_copy(err, cap, "ID token: no subject");
        } else {
            str_copy(out->subject, sizeof(out->subject), json_str(&pd, json_get(&pd, 0, "sub")));
            str_copy(out->email, sizeof(out->email), json_str(&pd, json_get(&pd, 0, "email")));
            str_copy(out->name, sizeof(out->name), json_str(&pd, json_get(&pd, 0, "name")));
            ok = true;
        }
    }
    if (pd.strs.data) SecureZeroMemory(pd.strs.data, pd.strs.cap);
    json_free(&pd);
    jwt_free(j);
    free(j);
    return ok;
}
