// Agent worktrees: base-branch choice, the rule text, git detection, the rule in the system prompt.
#include "agent/fsutil.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/prompt.h"
#include "project/skills.h"
#include "project/worktrees.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static void pick(const char* refs, const char* want) {
    char base[WORKTREE_BRANCH_CAP];
    worktree_pick_base(refs, (u32)strlen(refs), base, sizeof(base));
    CHECKF(!strcmp(base, want), "[%s] -> [%s], want [%s]", refs, base, want);
}

TEST(test_worktree_pick, "worktrees: base branch choice and rule text") {
    pick("", "");
    pick("master\nmain\n", "main");
    pick("master\r\ndev\r\n", "dev");
    pick("dev/feature\nmaster", "master");
    pick("devel\nmains\n", "");

    Vec<char> t = {};
    worktree_rule_text("C:\\work\\proj\\", "dev", "#", &t);
    vec_push(&t, '\0');
    if (g_verbose) printf("%s\n", t.data);
    CHECK(str_starts_with(t.data, "# Worktrees\n\n"));
    CHECK(strstr(t.data, "`git worktree add -b <name> .overseer/worktrees/<name> dev`"));
    CHECK(strstr(t.data, "C:/work/proj/.overseer/worktrees/<name>") && !strchr(t.data, '\\'));
    CHECK(strstr(t.data, "info/exclude") && !strstr(t.data, "no dev, main or master"));
    t.count = 0;
    worktree_rule_text("C:/p", "", "##", &t);
    vec_push(&t, '\0');
    CHECK(str_starts_with(t.data, "## Worktrees\n\n"));
    CHECK(strstr(t.data, "`git worktree add -b <name> .overseer/worktrees/<name>`") && strstr(t.data, "current branch"));
    vec_free(&t);
}

static bool git(const char* exe, const char* cwd, const char* const* args, u32 n) {
    Vec<char> cmd = {};
    cmdline_arg(&cmd, exe);
    for (u32 i = 0; i < n; ++i) cmdline_arg(&cmd, args[i]);
    vec_push(&cmd, '\0');
    static const char* const env[] = { "GIT_TERMINAL_PROMPT=0", "GIT_CONFIG_NOSYSTEM=1" };
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.cwd = cwd;
    o.env = env;
    o.env_count = ARRAY_COUNT(env);
    Proc pr = {};
    char err[256];
    i32 code = -1;
    const bool ok = proc_spawn(&pr, &o, err, sizeof(err)) && proc_wait(&pr, 10000, &code) && code == 0;
    proc_close(&pr);
    vec_free(&cmd);
    return ok;
}

TEST(test_worktree_git, "worktrees: base branch from a repository, rule in the prompt") {
    char exe[1024];
    if (!proc_find_exe("git.exe", nullptr, exe, sizeof(exe))) {
        if (g_verbose) printf("git not found: skipped\n");
        return;
    }
    char dir[PATH_CAP], path[PATH_CAP], err[256], base[WORKTREE_BRANCH_CAP];
    test_temp_path8("worktree-repo", dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s\\a.txt", dir);
    CHECK(fs_write_atomic(path, "a", 1, err, sizeof(err)));
    const char* init[] = { "-c", "init.defaultBranch=trunk", "init", "-q" };
    const char* add[] = { "add", "a.txt" };
    const char* commit[] = { "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false", "commit", "-q", "-m", "a" };
    CHECK(git(exe, dir, init, ARRAY_COUNT(init)) && git(exe, dir, add, ARRAY_COUNT(add)) &&
          git(exe, dir, commit, ARRAY_COUNT(commit)));
    CHECK(worktree_base_branch(dir, nullptr, 5000, base, sizeof(base)) && !base[0]);
    const char* const branches[] = { "master", "main", "dev" };     // each one added outranks the earlier ones
    for (const char* b : branches) {
        const char* br[] = { "branch", b };
        CHECK(git(exe, dir, br, ARRAY_COUNT(br)));
        CHECK(worktree_base_branch(dir, nullptr, 5000, base, sizeof(base)));
        CHECKF(!strcmp(base, b), "base [%s], want [%s]", base, b);
    }

    const SkillSources none = { "", "", "" };
    skills_set_sources(&none);
    const char* roots[] = { dir };
    PromptInputs in = {};
    in.roots = roots;
    in.root_count = 1;
    in.use_worktrees = true;
    Vec<char> cached = {}, rest = {};
    CHECK(prompt_build(&in, &cached, &rest));
    const char* env = strstr(cached.data, "# Environment");
    const char* rule = strstr(cached.data, "\n\n# Worktrees\n\n");
    CHECK(env && rule && rule > env && strstr(rule, ".overseer/worktrees/<name> dev`"));
    in.use_worktrees = false;
    CHECK(prompt_build(&in, &cached, &rest));
    CHECK(!strstr(cached.data, "# Worktrees"));
    vec_free(&cached);
    vec_free(&rest);
    skills_set_sources(nullptr);
}
