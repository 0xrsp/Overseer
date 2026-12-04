// Authorization request URL (RFC 6749 4.1.1 + PKCE).
#include "net/oauth.h"
#include "net/url.h"
#include <string.h>

static bool add(Vec<char>* f, const char* name, const char* value) {
    return !value || url_form_add(f, name, value);
}

bool oauth_authorize_url(const OAuthAuthorize* a, Vec<char>* out) {
    if (!a->endpoint || !a->client_id) return false;
    Vec<char> q = {};
    bool ok = add(&q, "response_type", "code") && add(&q, "client_id", a->client_id) &&
              add(&q, "redirect_uri", a->redirect_uri) && add(&q, "scope", a->scope) &&
              add(&q, "code_challenge", a->code_challenge) &&
              add(&q, "code_challenge_method", a->code_challenge ? "S256" : nullptr) && add(&q, "state", a->state);
    for (u32 i = 0; ok && i < a->extra_count; ++i) ok = add(&q, a->extra[i].name, a->extra[i].value);
    if (ok) {
        const char* ep = a->endpoint;
        const u32 ep_len = (u32)strlen(ep);
        const char sep = strchr(ep, '?') ? (ep_len && ep[ep_len - 1] != '?' && ep[ep_len - 1] != '&' ? '&' : 0) : '?';
        ok = vec_append(out, ep, ep_len) && (!sep || vec_push(out, sep)) && vec_append(out, q.data, q.count) &&
             vec_push(out, '\0');
        if (ok) --out->count;
    }
    vec_free(&q);
    return ok;
}
