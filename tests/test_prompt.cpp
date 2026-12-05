// Prompt assembly: sections and order, instruction files (dedupe, imports, cut), determinism, env block, git summary.
#include "agent/fsutil.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/env_info.h"
#include "project/prompt.h"
#include "project/skills.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static void put(const char* dir, const char* name, const char* text, u32 len = 0xFFFFFFFFu) {
    char path[PATH_CAP], err[256];
    snprintf(path, sizeof(path), "%s\\%s", dir, name);
    CHECKF(fs_write_atomic(path, text, len == 0xFFFFFFFFu ? (u32)strlen(text) : len, err, sizeof(err)), "%s", err);
}

static const char* after(const char* hay, const char* needle, const char* from) {
    const char* p = from ? strstr(from, needle) : nullptr;
    CHECKF(p != nullptr, "missing (in order) [%s] in:\n%s", needle, hay);
    return p ? p + strlen(needle) : nullptr;
}

TEST(test_prompt_build, "prompt: sections, order, instruction files") {
    char root[PATH_CAP], skills[PATH_CAP];
    test_temp_path8("prompt-proj", root, sizeof(root));
    test_temp_path8("prompt-skills", skills, sizeof(skills));
    put(root, "AGENTS.md", "\xEF\xBB\xBF# Agents\r\nUse tabs.\r\n");
    put(root, "CLAUDE.md", "# Agents\nUse tabs.\n\n");          // same text (BOM / CRLF / trailing blank lines aside)
    Vec<char> big = {};
    for (u32 i = 0; i < 30000; ++i) buf_append(&big, "gemini line\n", 12);     // 360 KB
    put(root, "GEMINI.md", big.data, big.count);
    vec_free(&big);
    char d[PATH_CAP];
    snprintf(d, sizeof(d), "%s\\zz-tool", skills);
    put(skills, "zz-tool\\SKILL.md", "---\nname: zz-tool\ndescription: Does zz things\n---\nBody\n");
    const SkillSources src = { skills, "", "" };
    skills_set_sources(&src);

    const char* roots[] = { root };
    PromptInputs in = {};
    in.roots = roots;
    in.root_count = 1;
    in.shell_desc = "Git Bash (C:/Program Files/Git/bin/bash.exe)";
    in.global_instructions = "  Global rule.\n";
    in.project_instructions = "Project rule.";
    in.read_agents_md = in.read_claude_md = in.read_gemini_md = true;
    in.model_desc = "Test Model (fake)";
    Vec<char> cached = {}, rest = {};
    CHECK(prompt_build(&in, &cached, &rest));
    CHECK(cached.data && cached.data[cached.count] == 0 && rest.data[rest.count] == 0);
    if (g_verbose) printf("==== cached ====\n%s\n==== rest (%u bytes) ====\n%.1200s\n", cached.data, rest.count, rest.data);

    const char* c = cached.data;
    CHECK(!strncmp(c, prompt_default_preamble(), strlen(prompt_default_preamble())));
    const char* p = after(c, "\n\n# Environment\n\n- Date: ", c);
    p = after(c, "- OS: Windows", p);
    p = after(c, "- Shell: Git Bash (C:/Program Files/Git/bin/bash.exe)\n", p);
    p = after(c, "- Model: Test Model (fake)\n", p);
    p = after(c, "- Project folder: ", p);
    p = after(c, "- Programs: ", p);
    p = after(c, "\n\n# Suggested replies\n\n", p);
    p = after(c, "\n\n# Skills\n\n", p);
    p = after(c, "- zz-tool: Does zz things", p);
    CHECK(!strstr(c, "SKILL.md"));
    CHECK(!strchr(c, '\\'));
    CHECK(c[cached.count - 1] != '\n');

    const char* r = rest.data;
    CHECK(str_starts_with(r, "# User instructions\n\nGlobal rule.\n\n# Project instructions\n\nProject rule.\n\n# AGENTS.md ("));
    p = after(r, "/AGENTS.md; CLAUDE.md has the same content)\n\n# Agents\nUse tabs.\n\n# GEMINI.md (", r);
    CHECK(!strstr(r, "# CLAUDE.md"));
    p = after(r, "gemini line\n", p);
    p = after(r, "[GEMINI.md is cut here: it has 352 KB, only the first 256 KB are included.", p);
    p = after(r, "Instruction files (AGENTS.md, CLAUDE.md, GEMINI.md) in subfolders", p);
    CHECK(rest.count > 256 * 1024 && rest.count < 258 * 1024);

    // Deterministic for identical inputs.
    Vec<char> cached2 = {}, rest2 = {};
    CHECK(prompt_build(&in, &cached2, &rest2));
    CHECK(cached2.count == cached.count && !memcmp(cached2.data, cached.data, cached.count));
    CHECK(rest2.count == rest.count && !memcmp(rest2.data, rest.data, rest.count));

    // 4-arg split: volatile session info (date, scratch folder) goes into dynamic, not cached; hide_browser / hide_peregrine.
    Vec<char> dynamic = {};
    CHECK(prompt_build(&in, &cached, &rest, &dynamic));
    CHECK(dynamic.data && dynamic.data[dynamic.count] == 0);
    CHECK(!strstr(cached.data, "- Date:") && !strstr(cached.data, "- Git:"));
    CHECK(strstr(cached.data, "# Environment\n\n- OS: Windows") != nullptr);
    CHECK(strstr(cached.data, "- Project folder: ") != nullptr);
    CHECK(strstr(dynamic.data, "# Session\n\n- Date: ") != nullptr);
    CHECK(strstr(cached.data, "mcp__ade__browser") && strstr(cached.data, "mcp__peregrine__"));

    in.hide_browser = true;
    in.hide_peregrine = true;
    in.is_scratch_chat = true;
    CHECK(prompt_build(&in, &cached, &rest, &dynamic));
    CHECK(!strncmp(cached.data, prompt_default_preamble(), strlen(prompt_default_preamble())));
    CHECK(!strstr(cached.data, "mcp__ade__browser") && !strstr(cached.data, "mcp__peregrine__"));
    CHECK(!strstr(cached.data, "- Project folder:") && !strstr(cached.data, "prompt-proj"));
    CHECK(strstr(dynamic.data, "- Scratch folder: ") && strstr(dynamic.data, "prompt-proj") && !strchr(dynamic.data, '\\'));
    in.hide_browser = in.hide_peregrine = in.is_scratch_chat = false;
    vec_free(&dynamic);

    // Flags, "@AGENTS.md" imports, override preamble, nothing to say.
    put(root, "CLAUDE.md", "@AGENTS.md\n");
    in.read_gemini_md = false;
    in.preamble_override = "Custom preamble.\n";
    in.global_instructions = "";
    in.project_instructions = "   ";
    CHECK(prompt_build(&in, &cached, &rest));
    CHECK(str_starts_with(cached.data, "Custom preamble.\n\n# Environment\n"));
    CHECK(str_starts_with(rest.data, "# AGENTS.md (") && strstr(rest.data, "; CLAUDE.md has the same content)") && !strstr(rest.data, "# GEMINI.md"));
    in.read_agents_md = false;
    CHECK(prompt_build(&in, &cached, &rest));
    CHECK(str_starts_with(rest.data, "# CLAUDE.md (") && strstr(rest.data, "\n\n@AGENTS.md\n\n"));
    in.read_claude_md = false;
    CHECK(prompt_build(&in, &cached, &rest));
    CHECK(rest.count == 0 && rest.data && rest.data[0] == 0);

    // No skills, no roots.
    const SkillSources none = { "", "", "" };
    skills_set_sources(&none);
    in.root_count = 0;
    in.shell_desc = in.model_desc = nullptr;
    CHECK(prompt_build(&in, &cached, &rest));
    CHECK(!strstr(cached.data, "# Skills") && !strstr(cached.data, "Project folder") && !strstr(cached.data, "Shell:"));

    // Changed-instructions note carries the new text.
    in.global_instructions = "New global rule.";
    Vec<char> note = {};
    prompt_instructions_changed_note(&in, &note);
    CHECK(note.data && note.data[note.count] == 0 && strstr(note.data, "changed during this session") &&
          strstr(note.data, "# User instructions\n\nNew global rule."));
    const char* back = prompt_note_rest(note.data);
    CHECK(back && str_starts_with(back, "# User instructions\n\nNew global rule."));
    CHECK(!prompt_note_rest("New global rule.") && !prompt_note_rest(nullptr));
    in.global_instructions = "";
    note.count = 0;
    prompt_instructions_changed_note(&in, &note);
    CHECK(note.data && strstr(note.data, "(no instructions)") && prompt_note_rest(note.data) && !prompt_note_rest(note.data)[0]);
    vec_free(&note);
    vec_free(&cached);
    vec_free(&rest);
    vec_free(&cached2);
    vec_free(&rest2);
    skills_set_sources(nullptr);
}

static bool run_git(const char* git, const char* cwd, const char* a1, const char* a2 = nullptr, const char* a3 = nullptr) {
    Vec<char> cmd = {};
    cmdline_arg(&cmd, git);
    const char* args[] = { a1, a2, a3 };
    for (const char* a : args)
        if (a) cmdline_arg(&cmd, a);
    vec_push(&cmd, '\0');
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.cwd = cwd;
    static const char* const env[] = { "GIT_TERMINAL_PROMPT=0", "GIT_CONFIG_NOSYSTEM=1" };
    o.env = env;
    o.env_count = 2;
    Proc pr = {};
    char err[256];
    i32 code = -1;
    bool ok = proc_spawn(&pr, &o, err, sizeof(err)) && proc_wait(&pr, 10000, &code) && code == 0;
    proc_close(&pr);
    vec_free(&cmd);
    return ok;
}

TEST(test_prompt_env, "prompt: environment block and git summary") {
    char buf[1024];
    env_windows_version(buf, sizeof(buf));
    CHECKF(!strncmp(buf, "Windows", 7) && strstr(buf, "(10.0."), "%s", buf);
    env_date(buf, sizeof(buf));
    CHECKF(strlen(buf) >= 14 && buf[4] == '-' && buf[7] == '-' && strchr(buf, '('), "%s", buf);
    env_programs(nullptr, buf, sizeof(buf));
    CHECKF(buf[0] != 0, "programs: %s", buf);
    if (g_verbose) printf("programs: %s\n", buf);

    char dir[PATH_CAP], git[1024];
    test_temp_path8("prompt-git", dir, sizeof(dir));
    put(dir, "a.txt", "a");
    CHECK(!env_git_summary(dir, nullptr, 2000, buf, sizeof(buf)) || strstr(buf, "branch"));   // maybe inside a repo already
    if (!proc_find_exe("git.exe", nullptr, git, sizeof(git))) {
        if (g_verbose) printf("git not found: summary test skipped\n");
        return;
    }
    CHECK(run_git(git, dir, "init", "-q"));
    put(dir, "b.txt", "b");
    CHECK(env_git_summary(dir, nullptr, 5000, buf, sizeof(buf)));
    if (g_verbose) printf("git: %s\n", buf);
    CHECKF(strstr(buf, "branch ") && strstr(buf, "(no commits yet)") && strstr(buf, "2 untracked"), "%s", buf);
}
