// Security review of the agent tools: shell rule splitting (ANSI-C quotes, cmd.exe rules, redirections), protected
// names, junctions out of the roots (fs_real_path / fs_confine, the file tools, glob, the skill tool), 8.3 names.
// Temp dirs only; junctions are made with `mklink /J` (no elevation needed).
#include "agent/fsutil.h"
#include "agent/perm.h"
#include "agent/tool.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/skills.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PermRule sec_rule(const char* text) {
    PermRule r;
    char err[128];
    const bool ok = perm_rule_parse(text, &r, err, sizeof(err));
    CHECKF(ok, "rule \"%s\": %s", text, err);
    return r;
}

static u8 sec_check(u8 mode, bool cmd_shell, const PermRule* rules, u32 n, const char* tool, u32 flags, const char* path,
                    const char* command, const char* root = "C:\\proj") {
    static const char* const extra[] = { "D:\\shared" };
    PermPolicy p = { mode, rules, n, root, extra, 1, cmd_shell };
    PermRequest r = { tool, flags, path, command };
    char why[256];
    return perm_check(&p, &r, why, sizeof(why));
}

static u8 shell_check(bool cmd_shell, const PermRule* rules, u32 n, const char* command) {
    return sec_check(PERM_ASK, cmd_shell, rules, n, "shell", TOOL_EXEC, nullptr, command);
}

TEST(test_sec_perm_shell_quotes, "sec: shell rules see through $'...' quotes and cmd.exe syntax") {
    const PermRule rules[] = { sec_rule("allow shell echo *") };
    // Bash: $'\'' is one quote character, so "; calc" runs. Splitting it as '...' hid the separators.
    CHECK(shell_check(false, rules, 1, "echo $'\\'' ; calc #'") == PA_ASK);
    CHECK(shell_check(false, rules, 1, "echo $'a\\'b'") == PA_ALLOW);
    // An escaped $ doesn't start an ANSI-C quote: '\' ends that quote, so "; calc" runs.
    CHECK(shell_check(false, rules, 1, "echo \\$'a\\' ; calc #'") == PA_ASK);
    CHECK(shell_check(false, rules, 1, "echo $[1+1]") == PA_ASK);
    CHECK(shell_check(false, rules, 1, "echo 'a ; b' \"c && d\"") == PA_ALLOW);
    CHECK(shell_check(false, rules, 1, "echo a\rcalc") == PA_ASK);

    // cmd.exe (no Git Bash): backslash and '...' don't quote, ^ escapes, %VAR% expands before parsing.
    CHECK(shell_check(false, rules, 1, "echo \\& calc") == PA_ALLOW);       // bash: an escaped &
    CHECK(shell_check(true, rules, 1, "echo \\& calc") == PA_ASK);
    CHECK(shell_check(true, rules, 1, "echo 'x & calc'") == PA_ASK);
    CHECK(shell_check(true, rules, 1, "echo \"x & y\"") == PA_ALLOW);
    CHECK(shell_check(true, rules, 1, "echo ^& y") == PA_ALLOW);
    CHECK(shell_check(true, rules, 1, "echo %COMSPEC%") == PA_ASK);
    CHECK(shell_check(true, rules, 1, "echo hi && calc") == PA_ASK);
    CHECK(shell_check(true, rules, 1, "echo hi 2>&1") == PA_ALLOW);
    const PermRule deny[] = { sec_rule("deny shell calc*") };
    CHECK(shell_check(true, deny, 1, "echo 'x & calc'") == PA_DENY);
}

TEST(test_sec_perm_redirect, "sec: allow rules don't cover output redirected into files") {
    const PermRule rules[] = { sec_rule("allow shell echo *"), sec_rule("allow shell git status*") };
    const u32 n = ARRAY_COUNT(rules);
    CHECK(shell_check(false, rules, n, "echo calc > .git/hooks/pre-commit") == PA_ASK);
    CHECK(shell_check(false, rules, n, "echo x>>~/.bashrc") == PA_ASK);
    CHECK(shell_check(false, rules, n, "echo x >| f") == PA_ASK);
    CHECK(shell_check(false, rules, n, "echo x >& out.txt") == PA_ASK);
    CHECK(shell_check(false, rules, n, "git status && echo x > f") == PA_ASK);
    CHECK(shell_check(false, rules, n, "echo x 2>&1") == PA_ALLOW);
    CHECK(shell_check(false, rules, n, "echo x >&2") == PA_ALLOW);
    CHECK(shell_check(false, rules, n, "echo x > /dev/null 2>&1") == PA_ALLOW);
    CHECK(shell_check(false, rules, n, "echo x &>/dev/null") == PA_ALLOW);
    CHECK(shell_check(false, rules, n, "echo x 2>/dev/null; git status") == PA_ALLOW);
    CHECK(shell_check(false, rules, n, "echo x >/dev/nullx") == PA_ASK);
    CHECK(shell_check(false, rules, n, "echo 'a > b'") == PA_ALLOW);
    CHECK(shell_check(true, rules, n, "echo x > nul") == PA_ALLOW);
    CHECK(shell_check(true, rules, n, "echo x > out.txt") == PA_ASK);
    const PermRule any[] = { sec_rule("allow shell") };
    CHECK(shell_check(false, any, 1, "echo x > f") == PA_ALLOW);       // a rule without a pattern covers everything
}

TEST(test_sec_perm_protected, "sec: writes to .git / agent / editor settings ask even in auto-edit") {
    struct Row { const char* path; u8 want; };
    static const Row rows[] = {
        { ".git/config", PA_ASK },
        { ".GIT/hooks/pre-commit", PA_ASK },
        { "sub/.git/config", PA_ASK },
        { ".overseer/worktrees/x/.git", PA_ASK },
        { ".claude/settings.json", PA_ASK },
        { ".codex/config.toml", PA_ASK },
        { ".vscode/tasks.json", PA_ASK },
        { ".mcp.json", PA_ASK },
        { ".ade/rules.ini", PA_ASK },
        { "D:/shared/.gemini/settings.json", PA_ASK },
        { "src/a.c", PA_ALLOW },
        { ".gitignore", PA_ALLOW },
        { "docs/.github/x.yml", PA_ALLOW },
        { ".overseer/worktrees/x/src/a.c", PA_ALLOW },
    };
    for (const Row& r : rows) {
        const u8 got = sec_check(PERM_AUTO_EDIT, false, nullptr, 0, "write", TOOL_WRITES, r.path, nullptr);
        CHECKF(got == r.want, "%s: got %u want %u", r.path, got, r.want);
    }
    // Reading is free; full mode and an explicit allow rule still allow; plan still denies.
    CHECK(sec_check(PERM_AUTO_EDIT, false, nullptr, 0, "read", TOOL_READONLY, ".git/config", nullptr) == PA_ALLOW);
    CHECK(sec_check(PERM_FULL, false, nullptr, 0, "write", TOOL_WRITES, ".git/config", nullptr) == PA_ALLOW);
    CHECK(sec_check(PERM_PLAN, false, nullptr, 0, "write", TOOL_WRITES, ".git/config", nullptr) == PA_DENY);
    const PermRule allow[] = { sec_rule("allow edit .vscode/**") };
    CHECK(sec_check(PERM_ASK, false, allow, 1, "edit", TOOL_WRITES, ".vscode/settings.json", nullptr) == PA_ALLOW);
    // Only names below the root count: a project inside a .claude folder edits freely.
    CHECK(sec_check(PERM_AUTO_EDIT, false, nullptr, 0, "write", TOOL_WRITES, "a.c", nullptr, "C:\\u\\.claude\\skills\\x") == PA_ALLOW);
}

// ---- junctions ----

static bool sec_junction(const char* link, const char* target) {
    wchar_t wl[PATH_CAP], wt[PATH_CAP], cmd[2 * PATH_CAP + 64];
    if (!wide_from_utf8_trunc(wl, PATH_CAP, link) || !wide_from_utf8_trunc(wt, PATH_CAP, target)) return false;
    _snwprintf_s(cmd, ARRAY_COUNT(cmd), _TRUNCATE, L"cmd.exe /d /c mklink /J \"%s\" \"%s\" >nul", wl, wt);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code == 0 && path_is_dir(link);
}

static void sec_put(const char* path, const char* text) {
    char err[256];
    CHECKF(fs_write_atomic(path, text, (u32)strlen(text), err, sizeof(err)), "put %s: %s", path, err);
}

namespace {
struct JunctionFx {
    char base[PATH_CAP], root[PATH_CAP], outside[PATH_CAP];
    bool ok;
};
}  // namespace

// <base>\root (the project) with root\lnk -> <base>\outside (holding secret.txt).
static void junction_fx(const char* name, JunctionFx* f) {
    char tmp[PATH_CAP], p[PATH_CAP], err[256];
    test_temp_path8(name, tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, f->base, PATH_CAP);
    snprintf(f->root, PATH_CAP, "%s\\root", f->base);
    snprintf(f->outside, PATH_CAP, "%s\\outside", f->base);
    fs_mkdirs(f->root, err, sizeof(err));
    snprintf(p, PATH_CAP, "%s\\secret.txt", f->outside);
    sec_put(p, "top secret\n");
    snprintf(p, PATH_CAP, "%s\\inside.txt", f->root);
    sec_put(p, "inside\n");
    snprintf(p, PATH_CAP, "%s\\lnk", f->root);
    f->ok = sec_junction(p, f->outside);
    if (!f->ok) printf("  (mklink /J failed: junction cases skipped)\n");
}

static bool sec_run(ToolCtx* ctx, const char* tool, const char* json, ToolResult* r) {
    tool_result_free(r);
    const ToolDef* d = tool_find(tool);
    if (!d) return false;
    tool_run(d, ctx, json, (u32)strlen(json), r);
    if (g_verbose) printf("  %s %s ->%s %s\n", tool, json, r->is_error ? " ERROR" : "", r->text.data);
    return !r->is_error;
}

static bool sec_has(const ToolResult* r, const char* s) { return r->text.data && strstr(r->text.data, s); }

TEST(test_sec_real_path, "sec: fs_real_path / fs_confine follow junctions, keep missing parts") {
    JunctionFx f;
    junction_fx("sec-real", &f);
    char p[PATH_CAP], out[PATH_CAP], real_outside[PATH_CAP];
    // Missing parts are appended as given; a path with no links stays under the root.
    snprintf(p, PATH_CAP, "%s\\new\\deeper\\x.txt", f.root);
    CHECK(fs_confine(f.root, p, out, PATH_CAP) && path_equal(out, p));
    CHECK(fs_confine(f.root, f.root, out, PATH_CAP) && path_equal(out, f.root));
    CHECK(fs_real_path("Q:\\surely\\missing\\x", out, PATH_CAP));      // nothing of it exists: kept as given
    if (!f.ok) return;
    CHECK(fs_real_path(f.outside, real_outside, PATH_CAP));
    snprintf(p, PATH_CAP, "%s\\lnk\\secret.txt", f.root);
    CHECK(fs_real_path(p, out, PATH_CAP) && path_inside(out, real_outside));
    CHECK(!fs_confine(f.root, p, out, PATH_CAP));
    snprintf(p, PATH_CAP, "%s\\lnk\\not\\there.txt", f.root);       // through the link, then missing
    CHECK(!fs_confine(f.root, p, out, PATH_CAP));
    snprintf(p, PATH_CAP, "%s\\lnk", f.root);
    CHECK(!fs_confine(f.root, p, out, PATH_CAP));

    // A root reached through a junction is fine as long as the path stays in it.
    char alias[PATH_CAP];
    snprintf(alias, PATH_CAP, "%s\\alias", f.base);
    if (sec_junction(alias, f.root)) {
        snprintf(p, PATH_CAP, "%s\\inside.txt", alias);
        CHECK(fs_confine(alias, p, out, PATH_CAP) && path_equal(out, p));
        snprintf(p, PATH_CAP, "%s\\lnk\\secret.txt", alias);
        CHECK(!fs_confine(alias, p, out, PATH_CAP));
    }
}

TEST(test_sec_short_names, "sec: 8.3 short names resolve to the real name (rules can't be dodged)") {
    char tmp[PATH_CAP], root[PATH_CAP], git[PATH_CAP], err[256];
    test_temp_path8("sec-short", tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, root, PATH_CAP);
    snprintf(git, PATH_CAP, "%s\\.git\\hooks", root);
    fs_mkdirs(git, err, sizeof(err));
    snprintf(git, PATH_CAP, "%s\\.git", root);
    wchar_t wl[PATH_CAP], ws[PATH_CAP];
    wide_from_utf8_trunc(wl, PATH_CAP, git);
    const DWORD n = GetShortPathNameW(wl, ws, PATH_CAP);
    char short8[PATH_CAP];
    if (!n || n >= PATH_CAP || !utf8_from_wide_trunc(short8, PATH_CAP, ws)) return;
    const char* sname = strrchr(short8, '\\');
    if (!sname || !strcmp(sname + 1, ".git")) {
        if (g_verbose) printf("  (no 8.3 names on this volume: skipped)\n");
        return;
    }
    char p[PATH_CAP], out[PATH_CAP];
    snprintf(p, PATH_CAP, "%s\\%s\\hooks\\pre-commit", root, sname + 1);
    CHECK(fs_confine(root, p, out, PATH_CAP));
    CHECKF(strstr(out, "\\.git\\hooks\\pre-commit") != nullptr, "got %s", out);
}

TEST(test_sec_tools_junction, "sec: file tools refuse paths that junctions lead out of the roots") {
    JunctionFx f;
    junction_fx("sec-tools", &f);
    if (!f.ok) return;
    ToolCtx ctx = {};
    ctx.root = f.root;
    ToolResult r = {};
    CHECK(sec_run(&ctx, "read", R"({"path":"inside.txt"})", &r) && sec_has(&r, "inside"));
    CHECK(!sec_run(&ctx, "read", R"({"path":"lnk/secret.txt"})", &r) && sec_has(&r, "link") && !sec_has(&r, "top secret"));
    CHECK(!sec_run(&ctx, "write", R"({"path":"lnk/planted.txt","content":"x"})", &r) && sec_has(&r, "link"));
    char planted[PATH_CAP];
    snprintf(planted, PATH_CAP, "%s\\planted.txt", f.outside);
    CHECK(!path_is_file(planted));
    CHECK(!sec_run(&ctx, "edit", R"({"path":"lnk/secret.txt","old_string":"top","new_string":"no"})", &r));
    CHECK(!sec_run(&ctx, "list", R"({"path":"lnk"})", &r));
    CHECK(!sec_run(&ctx, "grep", R"({"pattern":"secret","path":"lnk"})", &r));
    CHECK(!sec_run(&ctx, "glob", R"({"pattern":"*.txt","path":"lnk"})", &r));
    CHECK(!sec_run(&ctx, "glob", R"({"pattern":"lnk/*.txt"})", &r) && sec_has(&r, "outside"));
    CHECK(!sec_run(&ctx, "glob", R"({"pattern":"lnk/secret.txt"})", &r) && sec_has(&r, "outside"));
    // A walk from the root doesn't descend the junction.
    CHECK(sec_run(&ctx, "grep", R"({"pattern":"top secret"})", &r) && !sec_has(&r, "secret.txt"));
    // Approved by the user (allow_outside): it runs.
    ctx.allow_outside = true;
    CHECK(sec_run(&ctx, "read", R"({"path":"lnk/secret.txt"})", &r) && sec_has(&r, "top secret"));
    tool_result_free(&r);
}

TEST(test_sec_glob_outside, "sec: glob never touches a path outside the roots (UNC: NTLM leak)") {
    char tmp[PATH_CAP], root[PATH_CAP], err[256], other[PATH_CAP];
    test_temp_path8("sec-glob", tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, root, PATH_CAP);
    snprintf(other, PATH_CAP, "%s-other", root);
    fs_mkdirs(root, err, sizeof(err));
    fs_mkdirs(other, err, sizeof(err));
    char secret[PATH_CAP];
    snprintf(secret, PATH_CAP, "%s\\id_rsa", other);
    sec_put(secret, "key");
    ToolCtx ctx = {};
    ctx.root = root;
    ToolResult r = {};
    Vec<char> json = {};
    // A pattern without wildcards used to be stat'ed wherever it pointed: a file-existence oracle, and for
    // "//host/share/x" an SMB connection carrying the user's NTLM hash.
    JsonWriter w;
    jw_init(&w, &json);
    jw_obj_begin(&w);
    jw_key(&w, "pattern");
    jw_str(&w, secret);
    jw_obj_end(&w);
    CHECK(!sec_run(&ctx, "glob", json.data, &r) && sec_has(&r, "outside") && !sec_has(&r, "id_rsa\n"));
    CHECK(!sec_run(&ctx, "glob", R"({"pattern":"//sec-test-host.invalid/share/x.txt"})", &r) && sec_has(&r, "outside"));
    CHECK(!sec_run(&ctx, "glob", R"({"pattern":"//sec-test-host.invalid/share/*.txt"})", &r) && sec_has(&r, "outside"));
    // Approved folder outside: patterns may only name things inside that folder.
    json.count = 0;
    jw_init(&w, &json);
    jw_obj_begin(&w);
    jw_key(&w, "pattern");
    jw_str(&w, "C:/Windows/*.exe");
    jw_key(&w, "path");
    jw_str(&w, other);
    jw_obj_end(&w);
    ctx.allow_outside = true;
    CHECK(!sec_run(&ctx, "glob", json.data, &r) && sec_has(&r, "outside"));
    json.count = 0;
    jw_init(&w, &json);
    jw_obj_begin(&w);
    jw_key(&w, "pattern");
    jw_str(&w, "*");
    jw_key(&w, "path");
    jw_str(&w, other);
    jw_obj_end(&w);
    CHECK(sec_run(&ctx, "glob", json.data, &r) && sec_has(&r, "id_rsa"));
    vec_free(&json);
    tool_result_free(&r);
}

TEST(test_sec_skill_link, "sec: the skill tool's file argument can't follow a link out of the skill folder") {
    JunctionFx f;
    junction_fx("sec-skill", &f);
    if (!f.ok) return;
    char dir[PATH_CAP], p[PATH_CAP];
    snprintf(dir, PATH_CAP, "%s\\.ade\\skills\\demo", f.root);
    snprintf(p, PATH_CAP, "%s\\SKILL.md", dir);
    sec_put(p, "---\nname: demo\ndescription: Demo skill\n---\nBody\n");
    snprintf(p, PATH_CAP, "%s\\ref.md", dir);
    sec_put(p, "reference\n");
    snprintf(p, PATH_CAP, "%s\\out", dir);
    if (!sec_junction(p, f.outside)) return;
    const SkillSources none = { "", "", "" };
    skills_set_sources(&none);
    ToolCtx ctx = {};
    ctx.root = f.root;
    ToolResult r = {};
    CHECK(sec_run(&ctx, "skill", R"({"name":"demo","file":"ref.md"})", &r) && sec_has(&r, "reference"));
    CHECK(!sec_run(&ctx, "skill", R"({"name":"demo","file":"out/secret.txt"})", &r) && !sec_has(&r, "top secret"));
    tool_result_free(&r);
    skills_set_sources(nullptr);
}

TEST(test_sec_web_fetch_host, "sec: web_fetch refuses http:// URLs whose host parsers disagree on") {
    ToolCtx ctx = {};
    ToolResult r = {};
    CHECK(!sec_run(&ctx, "web_fetch", R"({"url":"http://sec-test.invalid\\@localhost/"})", &r) && sec_has(&r, "Only https"));
    CHECK(!sec_run(&ctx, "web_fetch", R"({"url":"http://localhost.sec-test.invalid/"})", &r) && sec_has(&r, "only allowed for local"));
    CHECK(!sec_run(&ctx, "web_fetch", R"({"url":"http://127.0.0.1.sec-test.invalid/"})", &r) && sec_has(&r, "only allowed for local"));
    tool_result_free(&r);
}
