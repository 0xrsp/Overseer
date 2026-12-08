// Accounts, Credential Manager secrets (test prefix only), harness folders, usage counters.
#include "acct/accounts.h"
#include "acct/usage.h"
#include "zc/str.h"
#include "project/paths.h"
#include "test.h"
#include <windows.h>
#include <wincred.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void use_scratch(const char* name, char* dir, u32 cap) {
    test_temp_path8(name, dir, cap);
    paths_init(dir, nullptr, false);
    acct_set_cred_prefix(test_cred_prefix());
}

static Account make(u8 provider, u8 kind, const char* label) {
    Account a = {};
    a.provider = provider;
    a.kind = kind;
    a.effort = EFF_DEFAULT;
    str_copy(a.label, sizeof(a.label), label);
    return a;
}

TEST(test_acct_table, "acct: add / find / remove / persistence, ids never reused") {
    char dir[PATH_CAP];
    use_scratch("acct", dir, sizeof(dir));
    AcctTable t = {};
    CHECK(!acct_load(&t));                          // missing file: empty table
    CHECK(t.rows.count == 0 && t.next_id == 1);
    Account a = make(PROV_ANTHROPIC, ACCT_API_KEY, "Work key");
    str_copy(a.model, sizeof(a.model), "claude-sonnet-5-5");
    a.effort = EFF_HIGH;
    a.color = 0xFF3366CCu;
    a.flags = AF_ROTATE;
    const u32 id1 = acct_add(&t, &a);
    Account b = make(PROV_OPENAI, ACCT_CHATGPT, "Plus \"plan\" = mine; #1");
    str_copy(b.base_url, sizeof(b.base_url), "https://chatgpt.example.invalid/backend-api");
    const u32 id2 = acct_add(&t, &b);
    const u32 id3 = acct_add(&t, &a);
    CHECK(id1 == 1 && id2 == 2 && id3 == 3);
    CHECK(acct_find(&t, id2) && acct_find(&t, id2)->created_ms > 0);
    u32 ids[4];
    CHECK(acct_by_provider(&t, PROV_ANTHROPIC, ids, 4) == 2 && ids[0] == 1 && ids[1] == 3);
    CHECK(acct_by_provider(&t, PROV_ANTHROPIC, ids, 1) == 2);
    CHECK(acct_remove(&t, id3) && !acct_find(&t, id3) && !acct_remove(&t, id3));
    acct_touch(&t, id1);
    CHECK(acct_find(&t, id1)->last_used_ms > 0);
    CHECK(acct_save(&t));

    AcctTable back = {};
    CHECK(acct_load(&back));
    CHECK(back.rows.count == 2 && back.next_id == 4);
    const Account* x = acct_find(&back, id1);
    CHECK(x && x->provider == PROV_ANTHROPIC && x->kind == ACCT_API_KEY && !strcmp(x->label, "Work key"));
    CHECK(x && !strcmp(x->model, "claude-sonnet-5-5") && x->effort == EFF_HIGH && x->color == 0xFF3366CCu && x->flags == AF_ROTATE);
    CHECK(x && x->created_ms == acct_find(&t, id1)->created_ms && x->last_used_ms == acct_find(&t, id1)->last_used_ms);
    const Account* y = acct_find(&back, id2);
    CHECK(y && y->kind == ACCT_CHATGPT && !strcmp(y->label, b.label) && !strcmp(y->base_url, b.base_url) && y->effort == EFF_DEFAULT);
    CHECK(acct_add(&back, &a) == 4);                // 3 was removed: never handed out again
    // The file never contains secrets: only metadata keys.
    char path[PATH_CAP];
    CHECK(paths_config_file("accounts.ini", path, sizeof(path)) && path_is_file(path));
    acct_free(&t);
    acct_free(&back);
}

TEST(test_acct_parse_bad, "acct: malformed accounts.ini rows are dropped") {
    AcctTable t = {};
    const char* text = "[Accounts]\nNextId=2\n"
                       "[Account]\nId=5\nKind=api_key\nProvider=google\nLabel=ok\n"
                       "[Account]\nId=5\nKind=api_key\nLabel=duplicate\n"
                       "[Account]\nId=0\nKind=api_key\n"
                       "[Account]\nId=6\nKind=quantum\n"
                       "[Account]\nId=7\nKind=harness\nHarness=unknown\n"
                       "[Account]\nId=8\nKind=harness\nHarness=codex\nProvider=anthropic\nConfigDir=C:\\x\n"
                       "[Account]\nId=abc\nKind=api_key\n";
    acct_parse(&t, text, strlen(text));
    CHECK(t.rows.count == 2);
    CHECK(acct_find(&t, 5) && !strcmp(acct_find(&t, 5)->label, "ok") && acct_find(&t, 5)->provider == PROV_GOOGLE);
    CHECK(acct_find(&t, 8) && acct_find(&t, 8)->provider == PROV_HARNESS && acct_find(&t, 8)->harness == HARNESS_CODEX);
    CHECK(t.next_id == 9);                          // past the highest id even when NextId says less
    acct_parse(&t, "\x01\x02garbage", 9);
    CHECK(t.rows.count == 0 && t.next_id == 1);
    acct_free(&t);
}

TEST(test_acct_harness, "acct: harness config folders and environment") {
    char dir[PATH_CAP];
    use_scratch("acct-harness", dir, sizeof(dir));
    AcctTable t = {};
    acct_parse(&t, nullptr, 0);
    Account c = make(PROV_NONE, ACCT_HARNESS, "Claude Max");
    c.harness = HARNESS_CLAUDE;
    Account x = make(PROV_NONE, ACCT_HARNESS, "Codex Pro");
    x.harness = HARNESS_CODEX;
    Account g = make(PROV_NONE, ACCT_HARNESS, "Antigravity");
    g.harness = HARNESS_AGY;
    const u32 ic = acct_add(&t, &c), ix = acct_add(&t, &x), ig = acct_add(&t, &g);
    CHECK(ic && ix && ig);
    CHECK(!acct_add(&t, &g));                        // one Antigravity login per Windows user
    Account bad = make(PROV_NONE, ACCT_HARNESS, "no harness");
    CHECK(!acct_add(&t, &bad));
    const Account* ac = acct_find(&t, ic);
    CHECK(ac && ac->provider == PROV_HARNESS && path_is_dir(ac->config_dir) && str_starts_with(ac->config_dir, dir));
    char name[64], value[PATH_CAP], expect[PATH_CAP];
    snprintf(expect, sizeof(expect), "%s\\harness\\%u", dir, ic);
    CHECK(acct_harness_env(ac, name, sizeof(name), value, sizeof(value)));
    CHECK(!strcmp(name, "CLAUDE_CONFIG_DIR") && !strcmp(value, expect));
    CHECK(acct_harness_env(acct_find(&t, ix), name, sizeof(name), value, sizeof(value)) && !strcmp(name, "CODEX_HOME"));
    CHECK(path_is_dir(value));
    CHECK(!acct_harness_env(acct_find(&t, ig), name, sizeof(name), value, sizeof(value)) && !name[0] && !value[0]);
    CHECK(!acct_find(&t, ig)->config_dir[0]);
    Account k = make(PROV_ANTHROPIC, ACCT_API_KEY, "key");
    CHECK(!acct_harness_env(acct_find(&t, acct_add(&t, &k)), name, sizeof(name), value, sizeof(value)));
    char small[8];
    CHECK(!acct_harness_env(ac, name, sizeof(name), small, sizeof(small)));     // doesn't fit: nothing half-written
    acct_free(&t);
}

TEST(test_acct_secrets, "acct: Credential Manager round trip (test prefix)") {
    acct_set_cred_prefix(test_cred_prefix());
    CHECK(!strcmp(acct_cred_prefix(), test_cred_prefix()));
    const u32 id = 900000000u + (GetCurrentProcessId() % 1000000u);      // unlikely to collide with a parallel run
    char got[ACCT_SECRET_MAX + 1];
    u32 len = 0;
    acct_secret_delete(id);
    CHECK(!acct_secret_get(id, got, sizeof(got), &len));
    const char* key = "sk-test-0123456789abcdefghijklmnopqrstuvwxyz";
    CHECK(acct_secret_set(id, key, (u32)strlen(key)));
    CHECK(acct_secret_get(id, got, sizeof(got), &len) && len == strlen(key) && !strcmp(got, key));
    char tiny[8];
    CHECK(!acct_secret_get(id, tiny, sizeof(tiny), &len));

    // A blob over one credential's size is split and joined back; a shorter one afterwards drops the extra parts.
    static char big[ACCT_SECRET_MAX];
    for (u32 i = 0; i < sizeof(big); ++i) big[i] = (char)('a' + i % 26);
    CHECK(acct_secret_set(id, big, 6000));
    CHECK(acct_secret_get(id, got, sizeof(got), &len) && len == 6000 && !memcmp(got, big, 6000));
    CHECK(acct_secret_set(id, big, 2560));          // exactly one part
    CHECK(acct_secret_get(id, got, sizeof(got), &len) && len == 2560);
    CHECK(!acct_secret_set(id, big, ACCT_SECRET_MAX + 1));      // too big: refused before reading

    ChatGptTokens tok = {};
    memset(tok.access_token, 'A', 3000);            // real access tokens are long JWTs
    str_copy(tok.refresh_token, sizeof(tok.refresh_token), "rt_\"quoted\"\\");
    tok.expires_at = 1893456000ull;
    str_copy(tok.account_id, sizeof(tok.account_id), "acc-123");
    CHECK(acct_chatgpt_set(id, &tok));
    static ChatGptTokens back;
    CHECK(acct_chatgpt_get(id, &back));
    CHECK(strlen(back.access_token) == 3000 && !strcmp(back.refresh_token, tok.refresh_token));
    CHECK(back.expires_at == tok.expires_at && !strcmp(back.account_id, "acc-123"));
    SecureZeroMemory(&back, sizeof(back));

    // Removing the account deletes every part.
    AcctTable t = {};
    Account a = {};
    a.id = id;
    a.kind = ACCT_API_KEY;
    vec_push(&t.rows, a);
    CHECK(acct_remove(&t, id));
    CHECK(!acct_secret_get(id, got, sizeof(got), &len));
    CHECK(acct_secret_delete(id));                  // nothing left: still fine
    wchar_t target[96];
    swprintf(target, 96, L"%hsacct/%u/2", test_cred_prefix(), id);
    PCREDENTIALW c = nullptr;
    CHECK(!CredReadW(target, CRED_TYPE_GENERIC, 0, &c));
    if (c) CredFree(c);

    // Purge: only what the filter takes, only under the prefix; a prefix without its '/' is refused.
    CHECK(acct_secret_set(id, key, 4) && acct_secret_set(id + 1, big, 3000));
    CHECK(acct_secret_purge("multi-acc-ade-test") == 0 && acct_secret_get(id, got, sizeof(got), &len));
    auto of_id = [](const char* t, void* u) {      // "<prefix>acct/<id>" and its "/<n>" parts
        char own[32];
        const int n = snprintf(own, sizeof(own), "/acct/%u", *(u32*)u);
        const char* at = strstr(t, own);
        return at && (!at[n] || at[n] == '/');
    };
    u32 other = id + 1;
    CHECK(acct_secret_purge(test_cred_prefix(), of_id, &other) == 2);      // 3000 bytes: two parts
    CHECK(acct_secret_get(id, got, sizeof(got), &len) && len == 4);
    CHECK(!acct_secret_get(id + 1, got, sizeof(got), &len));
    u32 self = id;
    CHECK(acct_secret_purge(test_cred_prefix(), of_id, &self) == 1 && !acct_secret_get(id, got, sizeof(got), &len));
    SecureZeroMemory(got, sizeof(got));
    acct_free(&t);
    CHECK(acct_kind_from_id("chatgpt") == ACCT_CHATGPT && acct_kind_from_id("x") == ACCT_KIND_COUNT);
    CHECK(harness_from_id("agy") == HARNESS_AGY && !strcmp(harness_id(HARNESS_CODEX), "codex"));
}

TEST(test_usage, "acct: usage counters aggregate and persist") {
    char dir[PATH_CAP], path[PATH_CAP];
    use_scratch("usage", dir, sizeof(dir));
    usage_clear();
    Usage u = {};
    u.input = 100;
    u.output = 50;
    u.cache_read = 1000;
    u.cache_write = 10;
    u.reasoning = 20;
    usage_add(1, &u, 1500, 20261203);
    usage_add(1, &u, 1500, 20261204);
    usage_add(1, &u, 1500, 20261204);
    usage_add(2, &u, 7, 20261204);
    usage_add(2, nullptr, 0);                       // today, no usage reported: one request
    UsageRow r = usage_sum(1, 20261204, 20261204);
    CHECK(r.requests == 2 && r.input == 200 && r.output == 100 && r.cache_read == 2000 && r.cache_write == 20 && r.reasoning == 40);
    CHECK(r.cost_micro_usd == 3000);
    r = usage_sum(0, 0, 0);
    CHECK(r.requests == 5 && r.input == 400 && r.cost_micro_usd == 4507);
    r = usage_sum(2, usage_today(), usage_today());
    CHECK(r.requests >= 1);
    CHECK(usage_today() > 20250101 && usage_today() < 99991231);
    CHECK(usage_save());
    CHECK(paths_data_file("usage.ini", path, sizeof(path)) && path_is_file(path));
    usage_clear();
    CHECK(usage_sum(0, 0, 0).requests == 0);
    CHECK(usage_load());
    r = usage_sum(0, 0, 0);
    CHECK(r.requests == 5 && r.input == 400 && r.cost_micro_usd == 4507);
    Vec<UsageRow> rows = {};
    usage_rows(&rows);
    CHECK(rows.count >= 3 && rows.data[0].day == 20261203 && rows.data[0].account == 1);
    vec_free(&rows);

    // Malformed lines are skipped; duplicates add up; overflow saturates.
    char text[512];
    snprintf(text, sizeof(text), "[Usage]\n3/20261201=1 2 3 4 5 6 7\n3/20261201=1 2 3 4 5 6 7\nbad=1 2\n4/2026=1 1 1 1 1 1 1\n"
                                 "5/20261201=1 2 3\n6/20261201=1 18446744073709551615 0 0 0 0 0\n6/20261201=1 5 0 0 0 0 0\n");
    char f[PATH_CAP];
    path_join(f, sizeof(f), dir, "usage-bad.ini");
    FILE* fp = fopen(f, "wb");
    if (fp) {
        fputs(text, fp);
        fclose(fp);
    }
    CHECK(usage_load(f));
    CHECK(usage_sum(3, 0, 0).requests == 2 && usage_sum(3, 0, 0).cost_micro_usd == 14);
    CHECK(usage_sum(4, 0, 0).requests == 0 && usage_sum(5, 0, 0).requests == 0);
    CHECK(usage_sum(6, 0, 0).input == UINT64_MAX);
    usage_clear();
}
