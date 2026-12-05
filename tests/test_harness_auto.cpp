// Default-login harness accounts (acct/harness_auto.h): auto-add rules, AF_VENDOR_LOGIN persistence / environment /
// removal safety, detection of fake vendor CLIs and their login status. The fakes are .cmd files in a scratch bin
// folder (harness_set_search_dir): no real vendor CLI ever runs.
#include "acct/accounts.h"
#include "acct/harness_auto.h"
#include "acct/harness_detect.h"
#include "core/str.h"
#include "project/paths.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

static void use_scratch(const char* name, char* dir, u32 cap) {
    test_temp_path8(name, dir, cap);
    paths_init(dir, nullptr, false);
    acct_set_cred_prefix(test_cred_prefix());
}

static bool write_file(const char* dir, const char* name, const char* text) {
    char p[PATH_CAP];
    if (!path_join(p, sizeof(p), dir, name)) return false;
    return file_write_atomic(p, text, (u32)strlen(text));
}

static u32 count_harness(const AcctTable* t, u8 h) {
    u32 n = 0;
    for (u32 i = 0; i < t->rows.count; ++i) n += t->rows.data[i].kind == ACCT_HARNESS && t->rows.data[i].harness == h;
    return n;
}

constexpr u8 ALL = (1u << HARNESS_CLAUDE) | (1u << HARNESS_CODEX) | (1u << HARNESS_AGY);

TEST(test_harness_auto_rules, "harness auto: one vendor-login account per harness, no duplicates, no resurrection") {
    char dir[PATH_CAP];
    use_scratch("hauto-rules", dir, sizeof(dir));
    AcctTable t = {};
    acct_parse(&t, nullptr, 0);
    u8 res[HARNESS_COUNT];
    CHECK(!harness_auto_apply(&t, 0, false, res));                // nothing installed: nothing added
    CHECK(t.rows.count == 0 && t.auto_added == 0);

    CHECK(harness_auto_apply(&t, (1u << HARNESS_CLAUDE) | (1u << HARNESS_CODEX), false, res));
    CHECK(res[HARNESS_CLAUDE] == HAUTO_ADDED && res[HARNESS_CODEX] == HAUTO_ADDED && res[HARNESS_AGY] == HAUTO_NONE);
    CHECK(t.rows.count == 2);
    const Account* c = acct_vendor_login(&t, HARNESS_CLAUDE);
    const Account* x = acct_vendor_login(&t, HARNESS_CODEX);
    CHECK(c && !strcmp(c->label, "Claude Code") && c->kind == ACCT_HARNESS && c->provider == PROV_HARNESS && !c->config_dir[0]);
    CHECK(x && !strcmp(x->label, "Codex") && !x->config_dir[0] && x->color && c && x->color != c->color);
    char probe[PATH_CAP];
    path_join(probe, sizeof(probe), dir, "harness");
    CHECK(!path_is_dir(probe));                                     // no folder was created for them

    // Re-run: no duplicates.
    CHECK(!harness_auto_apply(&t, ALL & ~(1u << HARNESS_AGY), false, res));
    CHECK(res[HARNESS_CLAUDE] == HAUTO_HAVE && t.rows.count == 2);

    // A second Claude account of the user's (own folder) doesn't count as the default login.
    Account own = {};
    own.kind = ACCT_HARNESS;
    own.harness = HARNESS_CLAUDE;
    str_copy(own.label, sizeof(own.label), "Work Max");
    const u32 own_id = acct_add(&t, &own);
    CHECK(own_id && acct_find(&t, own_id)->config_dir[0] && !(acct_find(&t, own_id)->flags & AF_VENDOR_LOGIN));
    Account dup = *acct_vendor_login(&t, HARNESS_CLAUDE);
    CHECK(!acct_add(&t, &dup));                                     // a second vendor-login Claude account is refused

    // The user removes the auto-added Claude account: a start doesn't bring it back, a scan does.
    CHECK(acct_remove(&t, acct_vendor_login(&t, HARNESS_CLAUDE)->id));
    CHECK(!harness_auto_apply(&t, (1u << HARNESS_CLAUDE), false, res) && res[HARNESS_CLAUDE] == HAUTO_SKIPPED);
    CHECK(!acct_vendor_login(&t, HARNESS_CLAUDE) && count_harness(&t, HARNESS_CLAUDE) == 1);
    CHECK(harness_auto_apply(&t, (1u << HARNESS_CLAUDE), true, res) && res[HARNESS_CLAUDE] == HAUTO_ADDED);
    CHECK(acct_vendor_login(&t, HARNESS_CLAUDE) && count_harness(&t, HARNESS_CLAUDE) == 2);
    CHECK(!harness_auto_apply(&t, (1u << HARNESS_CLAUDE), true, res) && res[HARNESS_CLAUDE] == HAUTO_HAVE);

    // Antigravity: a manually added account becomes the vendor-login one instead of a second account.
    Account g = {};
    g.kind = ACCT_HARNESS;
    g.harness = HARNESS_AGY;
    str_copy(g.label, sizeof(g.label), "My Antigravity");
    const u32 gid = acct_add(&t, &g);
    CHECK(gid && !(acct_find(&t, gid)->flags & AF_VENDOR_LOGIN));
    CHECK(harness_auto_apply(&t, (1u << HARNESS_AGY), false, res) && res[HARNESS_AGY] == HAUTO_ADOPTED);
    CHECK(count_harness(&t, HARNESS_AGY) == 1 && acct_vendor_login(&t, HARNESS_AGY) == acct_find(&t, gid));
    CHECK(!strcmp(acct_find(&t, gid)->label, "My Antigravity"));
    CHECK(t.auto_added == ALL);
    acct_free(&t);

    // Fresh table, Antigravity installed: added with its label.
    acct_parse(&t, nullptr, 0);
    CHECK(harness_auto_apply(&t, (1u << HARNESS_AGY), false, res) && res[HARNESS_AGY] == HAUTO_ADDED);
    CHECK(acct_vendor_login(&t, HARNESS_AGY) && !strcmp(acct_vendor_login(&t, HARNESS_AGY)->label, "Antigravity"));
    CHECK(!acct_add(&t, &g));                                       // still one Antigravity account
    acct_free(&t);
}

TEST(test_harness_auto_persist, "harness auto: AF_VENDOR_LOGIN and AutoAdded round trip, old files load") {
    char dir[PATH_CAP];
    use_scratch("hauto-persist", dir, sizeof(dir));
    AcctTable t = {};
    acct_parse(&t, nullptr, 0);
    harness_auto_apply(&t, ALL, false, nullptr);
    CHECK(acct_remove(&t, acct_vendor_login(&t, HARNESS_CODEX)->id));
    CHECK(acct_save(&t));
    AcctTable back = {};
    CHECK(acct_load(&back));
    CHECK(back.auto_added == ALL && back.rows.count == 2);
    CHECK(acct_vendor_login(&back, HARNESS_CLAUDE) && acct_vendor_login(&back, HARNESS_AGY) && !acct_vendor_login(&back, HARNESS_CODEX));
    CHECK(acct_vendor_login(&back, HARNESS_CLAUDE)->flags == AF_VENDOR_LOGIN);
    u8 res[HARNESS_COUNT];
    CHECK(!harness_auto_apply(&back, ALL, false, res) && res[HARNESS_CODEX] == HAUTO_SKIPPED);     // removed stays removed
    Vec<char> text = {};
    acct_write(&back, &text);
    vec_push(&text, '\0');
    CHECK(strstr(text.data, "AutoAdded=claude,codex,agy") != nullptr);
    vec_free(&text);
    acct_free(&back);
    acct_free(&t);

    // Files from before the flag: no AutoAdded, rows load as before.
    const char* old = "[Accounts]\nNextId=3\n[Account]\nId=1\nKind=harness\nHarness=claude\nFlags=0\nLabel=Old\nConfigDir=C:\\x\\harness\\1\n";
    acct_parse(&t, old, strlen(old));
    CHECK(t.rows.count == 1 && t.auto_added == 0 && !acct_vendor_login(&t, HARNESS_CLAUDE) && acct_find(&t, 1)->config_dir[0]);
    // Hand-edited / bad values: unknown names ignored, the flag only on harness rows, one per harness, no folder.
    const char* odd = "[Accounts]\nAutoAdded= codex , bogus,,agy\n"
                      "[Account]\nId=1\nKind=harness\nHarness=claude\nFlags=4\nConfigDir=C:\\Users\\me\\.claude\n"
                      "[Account]\nId=2\nKind=harness\nHarness=claude\nFlags=4\nConfigDir=C:\\y\n"
                      "[Account]\nId=3\nKind=api_key\nProvider=anthropic\nFlags=5\n";
    acct_parse(&t, odd, strlen(odd));
    CHECK(t.auto_added == ((1u << HARNESS_CODEX) | (1u << HARNESS_AGY)));
    CHECK(acct_find(&t, 1)->flags == AF_VENDOR_LOGIN && !acct_find(&t, 1)->config_dir[0]);
    CHECK(acct_find(&t, 2)->flags == 0 && !strcmp(acct_find(&t, 2)->config_dir, "C:\\y"));
    CHECK(acct_find(&t, 3)->flags == AF_DISABLED);
    acct_free(&t);
}

TEST(test_harness_auto_env_remove, "harness auto: vendor-login accounts get no environment and nothing to delete") {
    char dir[PATH_CAP];
    use_scratch("hauto-env", dir, sizeof(dir));
    AcctTable t = {};
    acct_parse(&t, nullptr, 0);
    harness_auto_apply(&t, ALL, false, nullptr);
    char name[64], value[PATH_CAP], owned[PATH_CAP];
    for (u8 h = HARNESS_CLAUDE; h < HARNESS_COUNT; ++h) {
        const Account* a = acct_vendor_login(&t, h);
        CHECK(a && !acct_harness_env(a, name, sizeof(name), value, sizeof(value)) && !name[0] && !value[0]);
        CHECK(a && !acct_owned_harness_dir(a, owned, sizeof(owned)) && !owned[0]);
    }
    // Even with a config dir forced into the row (corrupt state), the vendor-login account stays env-free and owns nothing.
    Account* c = acct_vendor_login(&t, HARNESS_CLAUDE);
    snprintf(c->config_dir, sizeof(c->config_dir), "%s\\harness\\%u", dir, c->id);
    CHECK(!acct_harness_env(c, name, sizeof(name), value, sizeof(value)));
    CHECK(!acct_owned_harness_dir(c, owned, sizeof(owned)));

    // A normal account owns its folder; anything else is refused.
    Account own = {};
    own.kind = ACCT_HARNESS;
    own.harness = HARNESS_CODEX;
    const Account* o = acct_find(&t, acct_add(&t, &own));
    CHECK(o && acct_owned_harness_dir(o, owned, sizeof(owned)) && !strcmp(owned, o->config_dir));
    CHECK(o && acct_harness_env(o, name, sizeof(name), value, sizeof(value)) && !strcmp(name, "CODEX_HOME"));
    char p[PATH_CAP];
    snprintf(p, sizeof(p), "%s\\harness\\..\\x", dir);
    CHECK(!acct_harness_dir_is_ours(p));
    snprintf(p, sizeof(p), "%s\\harness\\1\\sub", dir);
    CHECK(!acct_harness_dir_is_ours(p));
    snprintf(p, sizeof(p), "%s\\harness\\", dir);
    CHECK(!acct_harness_dir_is_ours(p));
    snprintf(p, sizeof(p), "%s\\harness\\.claude", dir);
    CHECK(!acct_harness_dir_is_ours(p));
    CHECK(!acct_harness_dir_is_ours("C:\\Users\\me\\.claude") && !acct_harness_dir_is_ours(""));
    snprintf(p, sizeof(p), "%s\\harness\\12", dir);
    CHECK(acct_harness_dir_is_ours(p));

    // Removing a vendor-login account removes the row only.
    const u32 cid = c->id, oid = o ? o->id : 0;
    c->config_dir[0] = 0;
    CHECK(acct_remove(&t, cid) && !acct_find(&t, cid));
    CHECK(acct_find(&t, oid) && path_is_dir(acct_find(&t, oid)->config_dir));
    acct_free(&t);
}

TEST(test_harness_login_parse, "harness auto: vendor login status output parsing") {
    HarnessLogin st;
    const char* in = "{\n  \"loggedIn\": true,\n  \"authMethod\": \"claude.ai\",\n  \"email\": \"dev@example.invalid\",\n"
                     "  \"subscriptionType\": \"max\"\n}\n";
    harness_login_parse(HARNESS_CLAUDE, in, (u32)strlen(in), 0, &st);
    CHECK(st.state == HLOGIN_SIGNED_IN && !strcmp(st.who, "dev@example.invalid") && !strcmp(st.method, "claude.ai · max"));
    const char* out = "warning: something\n{\"loggedIn\": false, \"authMethod\": \"none\", \"loginExpiresAt\": null}";
    harness_login_parse(HARNESS_CLAUDE, out, (u32)strlen(out), 1, &st);
    CHECK(st.state == HLOGIN_SIGNED_OUT && !st.who[0]);
    const char* key = "{\"loggedIn\": true, \"authMethod\": \"api_key\"}";
    harness_login_parse(HARNESS_CLAUDE, key, (u32)strlen(key), 0, &st);
    CHECK(st.state == HLOGIN_SIGNED_IN && !st.who[0] && !strcmp(st.method, "api_key"));
    harness_login_parse(HARNESS_CLAUDE, "Not logged in. Run claude auth login to authenticate.", 53, 1, &st);
    CHECK(st.state == HLOGIN_SIGNED_OUT);
    harness_login_parse(HARNESS_CLAUDE, "error: unknown command 'auth'\n", 30, 1, &st);
    CHECK(st.state == HLOGIN_UNKNOWN && !strcmp(st.detail, "error: unknown command 'auth'"));
    harness_login_parse(HARNESS_CLAUDE, "{\"loggedIn\": tru", 16, 0, &st);
    CHECK(st.state == HLOGIN_UNKNOWN);
    harness_login_parse(HARNESS_CLAUDE, nullptr, 5, 0, &st);
    CHECK(st.state == HLOGIN_UNKNOWN && st.detail[0]);

    harness_login_parse(HARNESS_CODEX, "Logged in using ChatGPT\r\n", 25, 0, &st);
    CHECK(st.state == HLOGIN_SIGNED_IN && !strcmp(st.method, "ChatGPT"));
    harness_login_parse(HARNESS_CODEX, "Logged in using an API key - sk-proj-***abcde\n", 46, 0, &st);
    CHECK(st.state == HLOGIN_SIGNED_IN && !strcmp(st.method, "API key") && !strstr(st.method, "sk-"));
    harness_login_parse(HARNESS_CODEX, "Not logged in\n", 14, 1, &st);
    CHECK(st.state == HLOGIN_SIGNED_OUT);
    harness_login_parse(HARNESS_CODEX, "Error checking login status: denied\n", 36, 1, &st);
    CHECK(st.state == HLOGIN_UNKNOWN && str_starts_with(st.detail, "Error checking"));
    harness_login_parse(HARNESS_AGY, "", 0, 0, &st);
    CHECK(st.state == HLOGIN_UNKNOWN && st.detail[0]);
}

TEST(test_harness_auto_detect, "harness auto: fake vendor CLIs detected, status run with the account's environment") {
    char dir[PATH_CAP], bin[PATH_CAP];
    use_scratch("hauto-detect", dir, sizeof(dir));
    path_join(bin, sizeof(bin), dir, "bin");
    CHECK(dir_create_all(bin));
    // Fake claude: --version, and `auth status --json` reporting signed in only for its default folder (no
    // CLAUDE_CONFIG_DIR) — as the real one does for the user's normal login vs. a fresh account folder.
    CHECK(write_file(bin, "claude.cmd",
                     "@echo off\r\n"
                     "if \"%1\"==\"--version\" (echo 9.9.999 ^(Claude Code^)& exit /b 0)\r\n"
                     "if \"%1 %2 %3\"==\"auth status --json\" goto status\r\n"
                     "echo unexpected %*& exit /b 2\r\n"
                     ":status\r\n"
                     "if defined CLAUDE_CONFIG_DIR (echo {\"loggedIn\": false, \"authMethod\": \"none\"}& exit /b 1)\r\n"
                     "echo {\"loggedIn\": true, \"authMethod\": \"claude.ai\", \"email\": \"fake@example.invalid\"}\r\n"));
    CHECK(write_file(bin, "codex.cmd",
                     "@echo off\r\n"
                     "if \"%1\"==\"--version\" (echo codex-cli 0.99.0& exit /b 0)\r\n"
                     "if \"%1 %2\"==\"login status\" (if defined CODEX_HOME (echo Not logged in 1>&2& exit /b 1) else (echo Logged in using ChatGPT 1>&2& exit /b 0))\r\n"
                     "exit /b 2\r\n"));
    harness_set_search_dir(bin);
    // The fakes decide by CLAUDE_CONFIG_DIR / CODEX_HOME: hide any the test process inherited (restored below).
    static wchar_t saved[2][1024];
    const wchar_t* const VARS[2] = { L"CLAUDE_CONFIG_DIR", L"CODEX_HOME" };
    bool had[2];
    for (u32 i = 0; i < 2; ++i) {
        const DWORD n = GetEnvironmentVariableW(VARS[i], saved[i], 1024);
        had[i] = n && n < 1024;
        SetEnvironmentVariableW(VARS[i], nullptr);
    }
    HarnessLaunch* l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
    CHECK(l);
    u8 installed = 0;
    for (u8 h = HARNESS_CLAUDE; l && h < HARNESS_COUNT; ++h) {
        harness_detect(h, l, true);
        if (l->vendor_exe[0]) installed |= (u8)(1u << h);
        if (h == HARNESS_CLAUDE) CHECKF(!strcmp(l->vendor_version, "9.9.999 (Claude Code)"), "version '%s'", l->vendor_version);
    }
    CHECK(installed == ((1u << HARNESS_CLAUDE) | (1u << HARNESS_CODEX)));     // no agy in the fake bin folder
    free(l);

    AcctTable t = {};
    acct_parse(&t, nullptr, 0);
    CHECK(harness_auto_apply(&t, installed, false, nullptr));
    CHECK(t.rows.count == 2 && acct_vendor_login(&t, HARNESS_CLAUDE) && acct_vendor_login(&t, HARNESS_CODEX));

    HarnessLogin st;
    harness_login_check(acct_vendor_login(&t, HARNESS_CLAUDE), &st);
    CHECKF(st.state == HLOGIN_SIGNED_IN && !strcmp(st.who, "fake@example.invalid"), "claude state %u '%s'", st.state, st.detail);
    harness_login_check(acct_vendor_login(&t, HARNESS_CODEX), &st);
    CHECKF(st.state == HLOGIN_SIGNED_IN && !strcmp(st.method, "ChatGPT"), "codex state %u '%s'", st.state, st.detail);
    // Accounts with their own folder get it in the environment: the fakes report them signed out.
    Account own = {};
    own.kind = ACCT_HARNESS;
    own.harness = HARNESS_CLAUDE;
    harness_login_check(acct_find(&t, acct_add(&t, &own)), &st);
    CHECK(st.state == HLOGIN_SIGNED_OUT);
    own.harness = HARNESS_CODEX;
    harness_login_check(acct_find(&t, acct_add(&t, &own)), &st);
    CHECK(st.state == HLOGIN_SIGNED_OUT);
    own.harness = HARNESS_AGY;
    harness_login_check(acct_find(&t, acct_add(&t, &own)), &st);
    CHECK(st.state == HLOGIN_UNKNOWN && st.detail[0]);

    // The background path lands in the cache.
    const Account* c = acct_vendor_login(&t, HARNESS_CLAUDE);
    harness_login_get(c, 0, &st, nullptr);
    CHECK(st.state == HLOGIN_CHECKING || st.state == HLOGIN_SIGNED_IN);
    for (u32 i = 0; i < 200 && st.state != HLOGIN_SIGNED_IN; ++i) {
        Sleep(50);
        harness_login_get(c, 0, &st, nullptr);
    }
    CHECK(st.state == HLOGIN_SIGNED_IN && st.checked_ms);
    harness_login_forget(c->id);
    acct_free(&t);
    harness_set_search_dir(nullptr);
    harness_detect_reset();
    for (u32 i = 0; i < 2; ++i)
        if (had[i]) SetEnvironmentVariableW(VARS[i], saved[i]);
}

TEST(test_harness_npx_cache, "harness detect: the adapter npx cached runs with node directly after an npx update; else npx") {
    char dir[PATH_CAP], bin[PATH_CAP], pkg[PATH_CAP], args_file[PATH_CAP];
    use_scratch("hauto-npx", dir, sizeof(dir));
    path_join(bin, sizeof(bin), dir, "bin");
    CHECK(dir_create_all(bin));
    // Fake npx: records its arguments. The cache lives in <search dir>\npm-cache; d820eb7d96bc2600 = the first 16
    // hex digits of sha512("@agentclientprotocol/claude-agent-acp"), npx's folder for it.
    CHECK(write_file(bin, "npx.cmd", "@echo off\r\n> \"%~dp0npx-args.txt\" echo %*\r\nexit /b 0\r\n"));
    path_join(args_file, sizeof(args_file), bin, "npx-args.txt");
    snprintf(pkg, sizeof(pkg), "%s\\npm-cache\\_npx\\d820eb7d96bc2600\\node_modules\\@agentclientprotocol\\claude-agent-acp", bin);
    harness_set_search_dir(bin);
    HarnessLaunch* l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
    CHECK(l);
    if (!l) return;

    // Nothing cached yet: npx runs the adapter (and downloads it), nothing ran during the scan.
    CHECK(harness_detect(HARNESS_CLAUDE, l, true));
    CHECKF(l->via_npx && !l->npx_cache && strstr(l->cmdline, "npx.cmd") && strstr(l->cmdline, "-y @agentclientprotocol/claude-agent-acp"), "%s", l->cmdline);
    CHECK(!path_is_file(args_file));

    // Cached, node on PATH: npx updates it first, then node runs the bin script.
    char dist[PATH_CAP];
    path_join(dist, sizeof(dist), pkg, "dist");
    CHECK(dir_create_all(dist));
    CHECK(write_file(dist, "index.js", "// adapter\n"));
    CHECK(write_file(pkg, "package.json", "{\"name\":\"@agentclientprotocol/claude-agent-acp\",\"bin\":{\"claude-agent-acp\":\"dist/index.js\"}}"));
    CHECK(write_file(bin, "node.exe", ""));
    CHECK(harness_detect(HARNESS_CLAUDE, l, true));
    CHECKF(l->npx_cache && !l->via_npx && strstr(l->cmdline, "node.exe") && strstr(l->cmdline, "claude-agent-acp\\dist\\index.js") && !strstr(l->cmdline, "npx.cmd"),
           "%s", l->cmdline);
    char args[512] = "";
    if (FILE* f = fopen(args_file, "rb")) {
        args[fread(args, 1, sizeof(args) - 1, f)] = 0;
        fclose(f);
    }
    CHECKF(strstr(args, "-y --package=@agentclientprotocol/claude-agent-acp -- node -e 0"), "npx args: %s", args);

    // "bin" as a plain path works too; one leaving the package folder falls back to npx.
    CHECK(write_file(pkg, "package.json", "{\"bin\":\"./dist/index.js\"}"));
    CHECK(harness_detect(HARNESS_CLAUDE, l, true));
    CHECKF(l->npx_cache && strstr(l->cmdline, "dist\\index.js"), "%s", l->cmdline);
    CHECK(write_file(pkg, "package.json", "{\"bin\":{\"claude-agent-acp\":\"../../../../evil.js\"}}"));
    CHECK(harness_detect(HARNESS_CLAUDE, l, true));
    CHECKF(l->via_npx && !l->npx_cache, "%s", l->cmdline);

    // node on PATH is a version-manager shim: the node it reports runs the adapter, so no shim stays alive beside it.
    CHECK(write_file(pkg, "package.json", "{\"bin\":\"dist/index.js\"}"));
    char fake[PATH_CAP], shim[PATH_CAP], real_dir[PATH_CAP], real[PATH_CAP];
    path_join(shim, sizeof(shim), bin, "node.exe");
    CHECK(CopyFileA(test_fake_exe("ade-fake-node.exe", fake, sizeof(fake)), shim, FALSE));
    path_join(real_dir, sizeof(real_dir), dir, "installs");
    CHECK(dir_create_all(real_dir));
    path_join(real, sizeof(real), real_dir, "node.exe");
    CHECK(write_file(real_dir, "node.exe", ""));
    char reported[PATH_CAP + 4];
    snprintf(reported, sizeof(reported), "%s\r\n", real);
    CHECK(write_file(bin, "node-real.txt", reported));
    CHECK(harness_detect(HARNESS_CLAUDE, l, true));
    CHECKF(l->npx_cache && strstr(l->cmdline, real) && !strstr(l->cmdline, shim), "%s", l->cmdline);

    // Output that isn't an existing absolute .exe keeps the shim.
    static const char* const BAD[] = { "node.exe\r\n", "C:\\no\\such\\node.exe\r\n", "garbage" };
    for (const char* b : BAD) {
        CHECK(write_file(bin, "node-real.txt", b));
        CHECK(harness_detect(HARNESS_CLAUDE, l, true));
        CHECKF(l->npx_cache && strstr(l->cmdline, shim), "%s -> %s", b, l->cmdline);
    }

    free(l);
    harness_set_search_dir(nullptr);
    harness_detect_reset();
}
