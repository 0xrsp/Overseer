#pragma once
// How a request for an account is authenticated and where it goes (worker thread, once per request so expiring
// tokens can be refreshed). ACCT_API_KEY: the provider's adapter + key headers. ACCT_CHATGPT (Sign in with
// ChatGPT): the ChatGPT backend variant + bearer token, refreshed when near expiry. Secrets are wiped after use.
#include "acct/accounts.h"
#include "llm/provider.h"

struct AccountAuth {
    const ProviderAdapter* ad;
    char base[512];             // base URL without a trailing '/'
    Vec<char> headers;          // "Name: value\r\n" lines (contain secrets: wiped by account_auth_free)
};

// False with a user-facing message when the account can't be used (no key, signed out, unsupported kind).
bool account_auth(const Account* acc, AccountAuth* out, char* err, u32 cap);
void account_auth_free(AccountAuth* a);
// True when sess_send may start a turn for the account (it has what account_auth needs, without network).
bool account_auth_ready(const Account* acc);
// A request made with `used` got HTTP 401 before streaming. For token accounts (Sign in with ChatGPT): forces a
// refresh and fills `out` for one resend (true); false with a user-facing message when it can't recover (API keys:
// always false). The loop calls it at most once per request.
bool account_auth_unauthorized(const Account* acc, const AccountAuth* used, AccountAuth* out, char* err, u32 cap);
