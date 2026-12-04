// Sign in with ChatGPT: sign-in flow, ID token checks, refresh scheduling / serialization, 401 handling, sign-out,
// account_auth and the ChatGPT plan adapter variant. Everything runs against the 127.0.0.1 fake in
// test_chatgpt_server.cpp; credentials use the test prefix and are deleted afterwards.
#include "acct/accounts.h"
#include "acct/chatgpt.h"
#include "agent/account_auth.h"
#include "core/json.h"
#include "core/str.h"
#include "llm/openai_chatgpt.h"
#include "llm/transcript.h"
#include "test.h"
#include "test_chatgpt.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

bool account_auth_unauthorized(const Account* acc, const AccountAuth* used, AccountAuth* out, char* err, u32 cap);
u32 llmt_path(const JsonDoc* d, const char* path);

namespace {

u32 test_id(u32 k) { return 910000000u + (GetCurrentProcessId() % 100000u) * 10u + k; }

u64 now_s() { return (u64)time(nullptr); }

bool setup(FakeAuth* fa) {
    acct_set_cred_prefix("multi-acc-ade-test/");
    if (!fake_auth_start(fa)) return false;
    char host[512];
    chatgpt_set_endpoints(fa->issuer, "http://127.0.0.1:9/", 0);
    chatgpt_set_host_file(test_temp_path8("chatgpt-host.ini", host, sizeof(host)));
    chatgpt_set_browser(fake_browser_open, fa);
    return true;
}

void teardown(FakeAuth* fa) {
    for (u32 k = 0; k < 10; ++k) acct_secret_delete(test_id(k));
    chatgpt_set_endpoints(nullptr, nullptr, -1);
    chatgpt_set_browser(nullptr, nullptr);
    chatgpt_set_host_file(nullptr);
    fake_auth_stop(fa);
}

u8 wait_signin(ChatGptSignIn* s) {
    for (u32 i = 0; i < 1000; ++i) {
        const u8 st = chatgpt_signin_state(s);
        if (st != SIGNIN_WAITING && st != SIGNIN_EXCHANGING) return st;
        Sleep(20);
    }
    return 0;
}

// Runs a sign-in to completion; returns the final state (job released unless `keep`).
u8 signin(u32 account, bool consent, ChatGptSignIn** keep = nullptr) {
    char err[256];
    ChatGptSignIn* s = chatgpt_signin_start(account, consent, nullptr, err, sizeof(err));
    if (!s) return 0;
    const u8 st = wait_signin(s);
    if (keep) *keep = s;
    else chatgpt_signin_release(s);
    return st;
}

void seed(const FakeAuth* fa, u32 id, const char* access, const char* refresh, u64 expires_at, bool plan = true) {
    static ChatGptCreds c;
    chatgpt_creds_wipe(&c);
    str_copy(c.client_id, sizeof(c.client_id), fa->client_id);
    str_copy(c.subject, sizeof(c.subject), fa->subject);
    str_copy(c.email, sizeof(c.email), "tester@example.invalid");
    str_copy(c.access_token, sizeof(c.access_token), access);
    str_copy(c.refresh_token, sizeof(c.refresh_token), refresh);
    str_copy(c.scope, sizeof(c.scope), plan ? "openid email chatgpt.tokens.use.direct offline_access" : "openid email offline_access");
    c.expires_at = expires_at;
    c.saved_at = now_s();
    chatgpt_creds_save(id, &c);
    chatgpt_creds_wipe(&c);
}

ChatGptCreds* load(u32 id) {
    static ChatGptCreds c;
    chatgpt_creds_load(id, &c);
    return &c;
}

bool has_header(const AccountAuth* a, const char* line) {
    if (!a->headers.data) return false;
    Vec<char> v = {};
    vec_append(&v, a->headers.data, a->headers.count);
    vec_push(&v, '\0');
    const bool ok = strstr(v.data, line) != nullptr;
    SecureZeroMemory(v.data, v.cap);
    vec_free(&v);
    return ok;
}

}  // namespace

TEST(test_chatgpt_refresh_rules, "chatgpt: refresh scheduling and plan scope") {
    CHECK(!chatgpt_needs_refresh(1000, 1000 + 3600, 0, false));
    CHECK(!chatgpt_needs_refresh(1000, 1000 + 301, 0, false));
    CHECK(chatgpt_needs_refresh(1000, 1000 + 299, 0, false));
    CHECK(chatgpt_needs_refresh(1000, 900, 0, false));                     // expired
    CHECK(chatgpt_needs_refresh(1000, 1000 + 3600, 0, true));              // forced (401)
    CHECK(!chatgpt_needs_refresh(1000, 1000 + 200, 2000, false));          // not before earliest_refresh_at ...
    CHECK(chatgpt_needs_refresh(1000, 1000 + 50, 2000, false));            // ... unless about to expire
    CHECK(chatgpt_needs_refresh(2100, 2100 + 200, 2000, false));
    CHECK(chatgpt_plan_granted("openid chatgpt.tokens.use.direct email"));
    CHECK(chatgpt_plan_granted("chatgpt.tokens.use.direct"));
    CHECK(!chatgpt_plan_granted("chatgpt.tokens.use.directx openid"));
    CHECK(!chatgpt_plan_granted("") && !chatgpt_plan_granted(nullptr));
}

TEST(test_chatgpt_signin_new, "chatgpt: first sign-in registers a client (PKCE, state, nonce, host id)") {
    FakeAuth* fa = (FakeAuth*)calloc(1, sizeof(FakeAuth));
    CHECK(setup(fa));
    const u32 id = test_id(0);
    ChatGptSignIn* s = nullptr;
    CHECK(signin(0, false, &s) == SIGNIN_OK);
    const FakeAuthorize* a = &fa->authorize;
    char want[128];
    snprintf(want, sizeof(want), "%s/api/accounts/authorize", fa->issuer);
    CHECK(!strcmp(a->endpoint, want));
    CHECK(!strcmp(a->client_id, "dynamic_agent_client") && !strcmp(a->response_type, "code"));
    CHECK(str_starts_with(a->redirect_uri, "http://127.0.0.1:") && strstr(a->redirect_uri, "/auth/callback"));
    CHECK(!strcmp(a->scope, "openid profile email offline_access resource.invoke chatgpt.tokens.use.direct"));
    CHECK(!strcmp(a->resource, "https://api.openai.com/v1") && !strcmp(a->method, "S256"));
    CHECK(strlen(a->code_challenge) == 43 && strlen(a->state) >= 43 && strlen(a->nonce) >= 43 && strcmp(a->state, a->nonce));
    CHECK(str_starts_with(a->host_id, "urn:uuid:") && strlen(a->host_id) == 45 && a->host_id[23] == '4');
    CHECK(a->has_agent_name && !strcmp(a->agent_name, "multi-acc-ade"));
    CHECK(!a->has_id_token_hint && !a->has_prompt);
    CHECK(fa->exchange_ok);                 // client id from the callback, PKCE verifier, redirect, resource
    char email[256];
    bool plan = false;
    chatgpt_signin_identity(s, email, sizeof(email), &plan);
    CHECK(!strcmp(email, "tester@example.invalid") && plan);
    char err[256];
    CHECK(chatgpt_signin_save(s, id, err, sizeof(err)));
    chatgpt_signin_identity(s, email, sizeof(email), &plan);
    CHECK(!strcmp(email, "tester@example.invalid"));       // identity survives the save
    chatgpt_signin_release(s);

    const ChatGptCreds* c = load(id);
    CHECK(!strcmp(c->client_id, "oaiapp_test123") && !strcmp(c->subject, "user-sub-1") && !strcmp(c->name, "Test User"));
    CHECK(!strcmp(c->access_token, "at-1") && !strcmp(c->refresh_token, "rt-1") && c->id_token[0]);
    CHECK(c->expires_at >= now_s() + 3500 && c->expires_at <= now_s() + 3700 && chatgpt_plan_granted(c->scope));
    ChatGptStatus st;
    CHECK(chatgpt_status(id, &st) && st.registered && st.signed_in && st.plan && !strcmp(st.email, "tester@example.invalid"));

    char h1[64], h2[64];
    CHECK(chatgpt_host_id(h1, sizeof(h1)) && chatgpt_host_id(h2, sizeof(h2)));
    CHECK(!strcmp(h1, h2) && !strcmp(h1, a->host_id));     // persisted, reused

    // Re-sign-in with the saved registration: issued client id + hints, no agent name; consent forced on request.
    CHECK(signin(id, true) == SIGNIN_OK);
    CHECK(!strcmp(a->client_id, "oaiapp_test123") && !a->has_agent_name && !strcmp(a->host_id, h1));
    CHECK(a->has_id_token_hint && !strcmp(a->login_hint, "tester@example.invalid"));
    CHECK(a->has_prompt && !strcmp(a->prompt, "consent"));

    // Another ChatGPT account in the browser, or another client in the callback: refused, account unchanged.
    str_copy(fa->subject, sizeof(fa->subject), "someone-else");
    CHECK(signin(id, false, &s) == SIGNIN_FAILED && strstr(chatgpt_signin_message(s), "different ChatGPT account"));
    chatgpt_signin_release(s);
    str_copy(fa->subject, sizeof(fa->subject), "user-sub-1");
    str_copy(fa->callback_client_id, sizeof(fa->callback_client_id), "oaiapp_other");
    CHECK(signin(id, false) == SIGNIN_FAILED);
    fa->callback_client_id[0] = 0;
    CHECK(!strcmp(load(id)->subject, "user-sub-1") && !strcmp(load(id)->client_id, "oaiapp_test123"));
    chatgpt_creds_wipe(load(id));
    teardown(fa);
    free(fa);
}

TEST(test_chatgpt_signin_failures, "chatgpt: declined, cancelled, no plan scope, bad ID tokens") {
    FakeAuth* fa = (FakeAuth*)calloc(1, sizeof(FakeAuth));
    CHECK(setup(fa));
    ChatGptSignIn* s = nullptr;
    fa->browser_declines = true;
    CHECK(signin(0, false, &s) == SIGNIN_FAILED && strstr(chatgpt_signin_message(s), "declined") && fa->exchanges == 0);
    chatgpt_signin_release(s);
    fa->browser_declines = false;

    fa->browser_ignores = true;
    char err[256];
    s = chatgpt_signin_start(0, false, nullptr, err, sizeof(err));
    for (u32 i = 0; i < 200 && !fa->opened; ++i) Sleep(10);
    chatgpt_signin_cancel(s);
    CHECK(wait_signin(s) == SIGNIN_CANCELLED);
    chatgpt_signin_release(s);
    fa->browser_ignores = false;

    fa->grant_plan = false;                 // signed in, plan usage declined on the consent screen
    CHECK(signin(0, false, &s) == SIGNIN_OK);
    bool plan = true;
    char email[256];
    chatgpt_signin_identity(s, email, sizeof(email), &plan);
    CHECK(!plan && email[0]);
    chatgpt_signin_release(s);
    fa->grant_plan = true;

    struct Fault {
        bool* flag;
        const char* expect;
    } faults[] = { { &fa->id_tamper, "signature" }, { &fa->id_alg_none, "algorithm" }, { &fa->id_expired, "expired" } };
    for (const Fault& f : faults) {
        *f.flag = true;
        CHECKF(signin(0, false, &s) == SIGNIN_FAILED && strstr(chatgpt_signin_message(s), f.expect), "fault %s", f.expect);
        chatgpt_signin_release(s);
        *f.flag = false;
    }
    str_copy(fa->id_aud, sizeof(fa->id_aud), "oaiapp_someone_else");
    CHECK(signin(0, false, &s) == SIGNIN_FAILED && strstr(chatgpt_signin_message(s), "another client"));
    chatgpt_signin_release(s);
    fa->id_aud[0] = 0;
    str_copy(fa->id_nonce, sizeof(fa->id_nonce), "replayed-nonce");
    CHECK(signin(0, false, &s) == SIGNIN_FAILED && strstr(chatgpt_signin_message(s), "nonce"));
    chatgpt_signin_release(s);
    teardown(fa);
    free(fa);
}

namespace {
struct FreshArgs {
    u32 id;
    u8 result;
    char token[64];
};
DWORD WINAPI fresh_thread(void* p) {
    FreshArgs* a = (FreshArgs*)p;
    ChatGptCreds* c = (ChatGptCreds*)malloc(sizeof(ChatGptCreds));
    char err[256];
    a->result = chatgpt_tokens_fresh(a->id, c, false, nullptr, err, sizeof(err));
    str_copy(a->token, sizeof(a->token), c->access_token);
    chatgpt_creds_wipe(c);
    free(c);
    return 0;
}
}  // namespace

TEST(test_chatgpt_refresh, "chatgpt: refresh near expiry, rotation, serialization, failures") {
    FakeAuth* fa = (FakeAuth*)calloc(1, sizeof(FakeAuth));
    CHECK(setup(fa));
    const u32 id = test_id(1);
    ChatGptCreds* c = (ChatGptCreds*)malloc(sizeof(ChatGptCreds));
    char err[256];

    seed(fa, id, "at-old", "rt-1", now_s() + 3600);             // fresh: no refresh
    CHECK(chatgpt_tokens_fresh(id, c, false, nullptr, err, sizeof(err)) == CGT_OK && !strcmp(c->access_token, "at-old"));
    CHECK(fa->refreshes == 0);

    seed(fa, id, "at-old", "rt-1", now_s() + 60);               // < 5 min left: refreshed and persisted
    CHECK(chatgpt_tokens_fresh(id, c, false, nullptr, err, sizeof(err)) == CGT_OK);
    CHECK(str_starts_with(c->access_token, "at-") && strcmp(c->access_token, "at-old") && fa->refreshes == 1);
    CHECK(!strcmp(load(id)->refresh_token, "rt-2") && load(id)->expires_at >= now_s() + 3500);
    CHECK(!strcmp(load(id)->client_id, "oaiapp_test123") && !strcmp(load(id)->access_token, c->access_token));
    CHECK(chatgpt_tokens_fresh(id, c, false, nullptr, err, sizeof(err)) == CGT_OK && fa->refreshes == 1);

    // Two threads at once: one refresh, both get the new token (the rotating refresh token is used once).
    seed(fa, id, "at-old", fa->refresh_valid, now_s() + 10);
    fa->refresh_delay_ms = 300;
    FreshArgs a1 = { id }, a2 = { id };
    HANDLE t[2] = { CreateThread(nullptr, 0, fresh_thread, &a1, 0, nullptr), CreateThread(nullptr, 0, fresh_thread, &a2, 0, nullptr) };
    WaitForMultipleObjects(2, t, TRUE, 30000);
    CloseHandle(t[0]);
    CloseHandle(t[1]);
    fa->refresh_delay_ms = 0;
    CHECK(a1.result == CGT_OK && a2.result == CGT_OK && fa->refreshes == 2);
    CHECK(!strcmp(a1.token, a2.token) && strcmp(a1.token, "at-old"));

    // Temporary failure: a still-valid token is used; an expired one fails with the credentials kept.
    fa->refresh_fail_503 = true;
    seed(fa, id, "at-still-valid", fa->refresh_valid, now_s() + 100);
    CHECK(chatgpt_tokens_fresh(id, c, false, nullptr, err, sizeof(err)) == CGT_OK && !strcmp(c->access_token, "at-still-valid"));
    seed(fa, id, "at-expired", fa->refresh_valid, now_s() - 10);
    CHECK(chatgpt_tokens_fresh(id, c, false, nullptr, err, sizeof(err)) == CGT_ERROR && err[0]);
    CHECK(!strcmp(load(id)->access_token, "at-expired"));
    fa->refresh_fail_503 = false;

    // Unusable refresh token: tokens cleared, registration kept, sign in again.
    seed(fa, id, "at-expired", "rt-dead", now_s() - 10);
    CHECK(chatgpt_tokens_fresh(id, c, false, nullptr, err, sizeof(err)) == CGT_NEED_SIGNIN && strstr(err, "sign in again"));
    ChatGptStatus st;
    CHECK(chatgpt_status(id, &st) && st.registered && !st.signed_in && !st.plan);
    CHECK(!load(id)->refresh_token[0] && !strcmp(load(id)->client_id, "oaiapp_test123"));
    CHECK(chatgpt_tokens_fresh(id, c, false, nullptr, err, sizeof(err)) == CGT_SIGNED_OUT);
    chatgpt_creds_wipe(load(id));
    chatgpt_creds_wipe(c);
    free(c);
    teardown(fa);
    free(fa);
}

TEST(test_chatgpt_account_auth, "chatgpt: account_auth headers, readiness, 401 refresh hook") {
    FakeAuth* fa = (FakeAuth*)calloc(1, sizeof(FakeAuth));
    CHECK(setup(fa));
    Account acc = {};
    acc.id = test_id(2);
    acc.kind = ACCT_CHATGPT;
    acc.provider = PROV_OPENAI;
    char err[256];
    AccountAuth auth = {}, again = {};
    CHECK(!account_auth_ready(&acc));
    CHECK(!account_auth(&acc, &auth, err, sizeof(err)) && strstr(err, "Signed out"));

    seed(fa, acc.id, "at-valid", fa->refresh_valid, now_s() + 3600);
    CHECK(account_auth_ready(&acc));
    CHECK(account_auth(&acc, &auth, err, sizeof(err)));
    CHECK(auth.ad == openai_chatgpt_adapter() && !strcmp(auth.base, "http://127.0.0.1:9"));
    CHECK(has_header(&auth, "Authorization: Bearer at-valid\r\n") && has_header(&auth, "Content-Type: application/json\r\n"));

    // 401: one forced refresh; a second 401 for the same (already replaced) token doesn't refresh again.
    CHECK(account_auth_unauthorized(&acc, &auth, &again, err, sizeof(err)) && fa->refreshes == 1);
    CHECK(!has_header(&again, "Bearer at-valid\r\n") && has_header(&again, "Authorization: Bearer at-"));
    AccountAuth third = {};
    CHECK(account_auth_unauthorized(&acc, &auth, &third, err, sizeof(err)) && fa->refreshes == 1);
    CHECK(third.headers.count == again.headers.count && !memcmp(third.headers.data, again.headers.data, third.headers.count));
    account_auth_free(&third);
    account_auth_free(&again);
    account_auth_free(&auth);

    Account key_acc = acc;                  // API-key accounts don't refresh on 401
    key_acc.kind = ACCT_API_KEY;
    CHECK(!account_auth_unauthorized(&key_acc, nullptr, &again, err, sizeof(err)));

    seed(fa, acc.id, "at-valid", fa->refresh_valid, now_s() + 3600, false);     // plan usage not granted
    CHECK(!account_auth_ready(&acc));
    CHECK(!account_auth(&acc, &auth, err, sizeof(err)) && strstr(err, "plan usage"));
    teardown(fa);
    free(fa);
}

TEST(test_chatgpt_sign_out, "chatgpt: sign-out revokes the refresh token and keeps the registration") {
    FakeAuth* fa = (FakeAuth*)calloc(1, sizeof(FakeAuth));
    CHECK(setup(fa));
    const u32 id = test_id(3);
    seed(fa, id, "at-x", "rt-xyz", now_s() + 3600);
    char msg[512];
    CHECK(chatgpt_sign_out(id, msg, sizeof(msg)));
    CHECK(fa->revokes == 1 && !strcmp(fa->last_revoked, "rt-xyz"));
    ChatGptStatus st;
    CHECK(chatgpt_status(id, &st) && st.registered && !st.signed_in && !strcmp(st.email, "tester@example.invalid"));
    CHECK(!load(id)->access_token[0] && !load(id)->id_token[0] && !strcmp(load(id)->client_id, "oaiapp_test123"));
    CHECK(chatgpt_sign_out(id, msg, sizeof(msg)) && fa->revokes == 1);     // nothing left to revoke
    chatgpt_creds_wipe(load(id));
    teardown(fa);
    free(fa);
}

TEST(test_chatgpt_adapter, "chatgpt: plan request variant, model list, error bodies") {
    const ProviderAdapter* ad = openai_chatgpt_adapter();
    Transcript t = {};
    tr_add_text(&t, tr_add_msg(&t, ROLE_USER), "hi");
    const u32 m = tr_add_msg(&t, ROLE_ASSISTANT, PROV_OPENAI);
    tr_add_tool_call(&t, m, "call_1", "read", "{\"path\":\"a\"}");
    tr_add_tool_result(&t, tr_add_msg(&t, ROLE_USER), "call_1", "text", 4, false);
    const ToolSpec tools[] = { { "read", "Read a file", "{\"type\":\"object\",\"properties\":{}}" } };
    RequestOpts o = {};
    o.model = "gpt-6.2-sol";
    o.tools = tools;
    o.tool_count = 1;
    o.flags = REQ_WEB_SEARCH;
    o.system_cached = "sys";
    char path[128];
    Vec<char> body = {};
    JsonDoc d = {};
    CHECK(ad->build_request(&t, &o, path, sizeof(path), &body) && !strcmp(path, "/v1/responses"));
    CHECK(json_parse(&d, body.data, body.count));
    CHECK(json_kind(&d, llmt_path(&d, "store")) == JSON_FALSE && json_kind(&d, llmt_path(&d, "stream")) == JSON_TRUE);
    CHECK(llmt_path(&d, "max_output_tokens") == JSON_NONE);
    CHECK(!strcmp(json_str(&d, llmt_path(&d, "tools.0.type")), "namespace") && !strcmp(json_str(&d, llmt_path(&d, "tools.0.name")), "ade"));
    CHECK(!strcmp(json_str(&d, llmt_path(&d, "tools.0.tools.0.name")), "read"));
    CHECK(!strcmp(json_str(&d, llmt_path(&d, "tools.1.type")), "web_search"));
    CHECK(!strcmp(json_str(&d, llmt_path(&d, "input.0.role")), "developer"));
    CHECK(!strcmp(json_str(&d, llmt_path(&d, "input.2.type")), "function_call") && !strcmp(json_str(&d, llmt_path(&d, "input.2.namespace")), "ade"));
    CHECK(!strcmp(json_str(&d, llmt_path(&d, "input.3.type")), "function_call_output"));
    json_free(&d);
    vec_free(&body);
    // The API-key adapter is unchanged.
    CHECK(provider_adapter(PROV_OPENAI)->build_request(&t, &o, path, sizeof(path), &body) && json_parse(&d, body.data, body.count));
    CHECK(!strcmp(json_str(&d, llmt_path(&d, "tools.0.type")), "function") && llmt_path(&d, "input.2.namespace") == JSON_NONE);
    json_free(&d);
    vec_free(&body);
    tr_free(&t);

    const char* models = "{\"models\":[{\"slug\":\"gpt-6.2-sol\",\"display_name\":\"GPT-6.2 Sol\",\"visibility\":\"list\"},"
                         "{\"slug\":\"internal\",\"visibility\":\"hide\"},{\"slug\":\"gpt-6-luna\",\"display_name\":\"Luna\","
                         "\"visibility\":\"list\",\"context_window\":400000},{\"display_name\":\"no slug\"}]}";
    Vec<ModelInfo> list = {};
    char next[64] = "x";
    CHECK(!strcmp(ad->models_path, "/v1/models") && ad->parse_models(models, (u32)strlen(models), &list, next, sizeof(next)));
    CHECK(list.count == 2 && !next[0] && !strcmp(list.data[0].id, "gpt-6.2-sol") && !strcmp(list.data[0].name, "GPT-6.2 Sol"));
    CHECK(!strcmp(list.data[1].id, "gpt-6-luna") && list.data[1].context == 400000);
    vec_free(&list);
    CHECK(!ad->parse_models("{\"nope\":1}", 10, &list, next, sizeof(next)));
    vec_free(&list);

    char msg[512];
    bool retry = true;
    const char* detail = "{\"detail\":\"Region not permitted\"}";
    CHECK(ad->parse_error(403, detail, (u32)strlen(detail), msg, sizeof(msg), &retry) && strstr(msg, "Region not permitted") && !retry);
    CHECK(ad->parse_error(503, detail, (u32)strlen(detail), msg, sizeof(msg), &retry) && retry);
    const char* limit = "{\"error\":{\"message\":\"Limit reached\",\"code\":\"subscription_sharing_usage_limit_exceeded\"}}";
    CHECK(ad->parse_error(429, limit, (u32)strlen(limit), msg, sizeof(msg), &retry) && !retry && strstr(msg, "chatgpt.com/settings/usage"));
    const char* unavail = "{\"error\":{\"message\":\"Try later\",\"code\":\"subscription_sharing_usage_unavailable\"}}";
    CHECK(ad->parse_error(503, unavail, (u32)strlen(unavail), msg, sizeof(msg), &retry) && retry);
    CHECK(!ad->parse_error(401, "", 0, msg, sizeof(msg), &retry) && !retry && strstr(msg, "sign in again"));
}
