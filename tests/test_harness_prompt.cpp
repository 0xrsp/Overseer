// Harness instructions (agent/harness_prompt.cpp): the fixed sections every harness agent gets, skills, Peregrine
// hints, and @import dedup.
#include "agent/fsutil.h"
#include "agent/harness_internal.h"
#include "project/skills.h"
#include "test.h"
#include <stdio.h>
#include <string.h>
#include <windows.h>

TEST(test_harness_prompt_fixed, "harness prompt: parallel work and no-attribution commit rule for every harness") {
    TurnCopy t = {};
    const u8 harnesses[] = { HARNESS_CLAUDE, HARNESS_CODEX, HARNESS_AGY };
    for (u8 h : harnesses) {
        Vec<char> out = {};
        hprompt_instructions(&t, h, &out);
        buf_append(&out, "", 1);
        const char* s = out.data ? out.data : "";
        CHECKF(!strncmp(s, "# Instructions from Overseer\n", 29), "%s", s);
        const char* par = strstr(s, "\n## Parallel work\n");
        const char* com = strstr(s, "\n## Commits\n\nNever add attribution to commits or pull requests: no Co-Authored-By");
        CHECKF(par && com && par < com, "%s", s);
        vec_free(&out);
    }
}

TEST(test_harness_prompt_imports, "harness prompt: @import shim files are deduplicated across harnesses") {
    char root[PATH_CAP], path[PATH_CAP], err[256];
    test_temp_path8("hprompt-imp", root, sizeof(root));
    snprintf(path, sizeof(path), "%s\\AGENTS.md", root);
    CHECKF(fs_write_atomic(path, "Shared project rules.\n", 22, err, sizeof(err)), "%s", err);
    snprintf(path, sizeof(path), "%s\\CLAUDE.md", root);
    CHECKF(fs_write_atomic(path, "@./AGENTS.md\n", 13, err, sizeof(err)), "%s", err);
    snprintf(path, sizeof(path), "%s\\GEMINI.md", root);
    CHECKF(fs_write_atomic(path, "@AGENTS.md\n", 11, err, sizeof(err)), "%s", err);

    TurnCopy t = {};
    t.root = root;
    t.read_agents_md = t.read_claude_md = t.read_gemini_md = true;

    const u8 harnesses[] = { HARNESS_CLAUDE, HARNESS_CODEX, HARNESS_AGY };
    for (u8 h : harnesses) {
        Vec<char> out = {};
        hprompt_instructions(&t, h, &out);
        buf_append(&out, "", 1);
        const char* s = out.data ? out.data : "";
        // None of the harnesses should get a redundant @import shim or re-injected AGENTS.md.
        CHECKF(!strstr(s, "@./AGENTS.md") && !strstr(s, "@AGENTS.md"), "harness %u got shim:\n%s", h, s);
        CHECKF(!strstr(s, "Shared project rules."), "harness %u got duplicate AGENTS.md:\n%s", h, s);
        vec_free(&out);
    }
}

TEST(test_harness_prompt_skills_and_peregrine, "harness prompt: bundled skills index, per-harness filtering and Peregrine hints") {
    char base[PATH_CAP], bundled[PATH_CAP], proj[PATH_CAP], bin[PATH_CAP], path[PATH_CAP], err[256];
    test_temp_path8("hprompt-sk", base, sizeof(base));
    snprintf(bundled, sizeof(bundled), "%s\\bundled", base);
    snprintf(proj, sizeof(proj), "%s\\proj", base);
    snprintf(bin, sizeof(bin), "%s\\bin", base);

    test_data_path("..\\..\\skills", path, sizeof(path));
    const SkillSources src = { path, "", "" };
    skills_set_sources(&src);

    // Clear ADE_PEREGRINE if set in the host environment so we test both with and without peregrine-cli.exe.
    wchar_t saved_pg[1024];
    const DWORD had_pg = GetEnvironmentVariableW(L"ADE_PEREGRINE", saved_pg, 1024);
    if (had_pg) SetEnvironmentVariableW(L"ADE_PEREGRINE", nullptr);

    // 1. Peregrine active (!hide_peregrine), browser active (!hide_browser).
    TurnCopy t = {};
    t.root = proj;
    t.bin_dir = bin;
    Vec<char> claude = {}, agy = {}, codex = {};
    hprompt_instructions(&t, HARNESS_CLAUDE, &claude); buf_append(&claude, "", 1);
    hprompt_instructions(&t, HARNESS_AGY, &agy); buf_append(&agy, "", 1);
    hprompt_instructions(&t, HARNESS_CODEX, &codex); buf_append(&codex, "", 1);

    CHECKF(strstr(agy.data, "\n## Reverse engineering\n\nUse the `peregrine` MCP server") != nullptr, "%s", agy.data);
    CHECKF(strstr(agy.data, "\n## Skills\n") != nullptr, "%s", agy.data);
    CHECKF(strstr(agy.data, "- peregrine (") && strstr(agy.data, "/skills/peregrine/SKILL.md): "), "%s", agy.data);
    CHECKF(strstr(agy.data, "- ade-browser-testing (") != nullptr, "%s", agy.data);
    // windows-from-bash is kept for Claude Code (Git Bash) and omitted for PowerShell-based Codex / Antigravity.
    CHECKF(strstr(claude.data, "- windows-from-bash (") != nullptr, "%s", claude.data);
    CHECKF(!strstr(agy.data, "windows-from-bash") && !strstr(codex.data, "windows-from-bash"), "%s", agy.data);
    vec_free(&claude); vec_free(&agy); vec_free(&codex);

    // 2. Peregrine disabled AND no peregrine-cli.exe in bin_dir; browser disabled: omit both hints and gated skills.
    t.hide_peregrine = true;
    t.hide_browser = true;
    hprompt_instructions(&t, HARNESS_AGY, &agy); buf_append(&agy, "", 1);
    CHECKF(!strstr(agy.data, "## Reverse engineering") && !strstr(agy.data, "- peregrine ("), "%s", agy.data);
    CHECKF(!strstr(agy.data, "ade-browser-testing"), "%s", agy.data);
    CHECKF(strstr(agy.data, "- git-workflow (") != nullptr, "%s", agy.data);
    vec_free(&agy);

    // 3. Peregrine disabled in settings, but peregrine-cli.exe is bundled: emit opt-in hint + keep peregrine skill.
    snprintf(path, sizeof(path), "%s\\peregrine-cli.exe", bin);
    CHECKF(fs_write_atomic(path, "stub", 4, err, sizeof(err)), "%s", err);
    hprompt_instructions(&t, HARNESS_AGY, &agy); buf_append(&agy, "", 1);
    CHECKF(strstr(agy.data, "## Reverse engineering") && strstr(agy.data, "\"peregrine\": true") && strstr(agy.data, "peregrine-cli"), "%s", agy.data);
    CHECKF(strstr(agy.data, "- peregrine (") != nullptr, "%s", agy.data);
    vec_free(&agy);

    // 4. Native project override (.gemini/skills/git-workflow) suppresses the bundled copy for Antigravity.
    snprintf(path, sizeof(path), "%s\\.gemini\\skills\\git-workflow\\SKILL.md", proj);
    CHECKF(fs_write_atomic(path, "---\nname: git-workflow\ndescription: custom\n---\n", 47, err, sizeof(err)), "%s", err);
    hprompt_instructions(&t, HARNESS_AGY, &agy); buf_append(&agy, "", 1);
    hprompt_instructions(&t, HARNESS_CLAUDE, &claude); buf_append(&claude, "", 1);
    CHECKF(!strstr(agy.data, "- git-workflow ("), "%s", agy.data);
    CHECKF(strstr(claude.data, "- git-workflow (") != nullptr, "%s", claude.data);
    vec_free(&agy); vec_free(&claude);

    if (had_pg) SetEnvironmentVariableW(L"ADE_PEREGRINE", saved_pg);
    skills_set_sources(nullptr);
}
