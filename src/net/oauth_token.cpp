// Token endpoint request (RFC 6749 4.1.3 / 6) and response parsing.
#include "net/oauth.h"
#include "net/url.h"
#include "core/json.h"
#include "core/str.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static void wipe_free(char** s) {
    if (*s) {
        SecureZeroMemory(*s, strlen(*s));
        free(*s);
    }
    *s = nullptr;
}

void oauth_tokens_free(OAuthTokens* t) {
    wipe_free(&t->access_token);
    wipe_free(&t->refresh_token);
    wipe_free(&t->id_token);
    *t = {};
}

static char* dup_member(const JsonDoc* d, const char* key) {
    const u32 n = json_get(d, 0, key);
    if (json_kind(d, n) != JSON_STRING) return nullptr;
    const JsonNode* node = json_node(d, n);
    if (!node->len) return nullptr;
    char* s = (char*)malloc(node->len + 1);
    if (s) {
        memcpy(s, d->strs.data + node->str, node->len);
        s[node->len] = 0;
    }
    return s;
}

bool oauth_tokens_parse(const char* json, u32 len, OAuthTokens* out) {
    oauth_tokens_free(out);
    JsonDoc d = {};
    if (!json_parse(&d, json, len) || json_kind(&d, 0) != JSON_OBJECT) {
        json_free(&d);
        str_copy(out->error, sizeof(out->error), "invalid token response");
        return false;
    }
    out->access_token = dup_member(&d, "access_token");
    out->refresh_token = dup_member(&d, "refresh_token");
    out->id_token = dup_member(&d, "id_token");
    const u32 tt = json_get(&d, 0, "token_type");
    if (json_kind(&d, tt) == JSON_STRING) str_copy(out->token_type, sizeof(out->token_type), json_str(&d, tt));
    const u32 ex = json_get(&d, 0, "expires_in");
    if (!json_u64(&d, ex, &out->expires_in)) out->expires_in = 0;
    const u32 er = json_get(&d, 0, "error");
    if (json_kind(&d, er) == JSON_STRING) str_copy(out->error, sizeof(out->error), json_str(&d, er));
    const u32 ed = json_get(&d, 0, "error_description");
    if (json_kind(&d, ed) == JSON_STRING)
        str_copy(out->error_description, sizeof(out->error_description), json_str(&d, ed));
    SecureZeroMemory(d.strs.data, d.strs.count);
    json_free(&d);
    if (!out->access_token && !out->error[0]) str_copy(out->error, sizeof(out->error), "no access_token in response");
    return out->access_token != nullptr;
}

bool oauth_token_request(const char* token_url, const OAuthField* fields, u32 count, OAuthTokens* out, HttpResult* res,
                         const volatile bool* cancel) {
    oauth_tokens_free(out);
    *res = {};
    Vec<char> form = {};
    bool ok = true;
    for (u32 i = 0; ok && i < count; ++i)
        if (fields[i].value) ok = url_form_add(&form, fields[i].name, fields[i].value);
    if (!ok) {
        SecureZeroMemory(form.data, form.cap);
        vec_free(&form);
        str_copy(out->error, sizeof(out->error), "out of memory");
        return false;
    }
    HttpRequest req = {};
    req.method = "POST";
    req.url = token_url;
    req.headers = "Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n";
    req.body = form.data;
    req.body_len = form.count;
    req.connect_timeout_ms = 30000;
    req.idle_timeout_ms = 60000;
    req.max_response_bytes = 1024 * 1024;
    Vec<char> body = {};
    const bool got = http_request_sync(&req, &body, res, cancel);
    SecureZeroMemory(form.data, form.cap);
    vec_free(&form);
    bool result = false;
    if (!got) {
        snprintf(out->error, sizeof(out->error), "token request failed: %s", res->error);
    } else {
        const bool parsed = oauth_tokens_parse(body.data, body.count, out);
        if (res->status < 200 || res->status >= 300) {
            if (!out->error[0] || !strcmp(out->error, "no access_token in response") ||
                !strcmp(out->error, "invalid token response"))
                snprintf(out->error, sizeof(out->error), "token endpoint returned HTTP %u", res->status);
            wipe_free(&out->access_token);
            wipe_free(&out->refresh_token);
            wipe_free(&out->id_token);
        } else {
            result = parsed;
        }
    }
    if (body.data) SecureZeroMemory(body.data, body.cap);
    vec_free(&body);
    return result;
}
