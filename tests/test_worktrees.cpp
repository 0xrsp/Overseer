// Agent worktrees: base-branch choice, the rule text, git detection, the rule in the system prompt.
#include "agent/fsutil.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/prompt.h"
#include "project/skills.h"
#include "project/worktrees.h"
#include "test.h"
#include <windows.h>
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

static u64 test_now_utc_ms() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (u.QuadPart - 116444736000000000ULL) / 10000ULL;
}

TEST(test_worktree_parse_and_summary, "worktrees: porcelain list parser and cleanup summary") {
    const char* sample =
        "worktree C:/proj/main\r\n"
        "HEAD 1111111111111111111111111111111111111111\r\n"
        "branch refs/heads/dev\r\n"
        "\r\n"
        "worktree C:/proj/main/.overseer/worktrees/feat-a\n"
        "HEAD 2222222222222222222222222222222222222222\n"
        "branch refs/heads/feat-a\n"
        "locked working on it\n"
        "\n"
        "worktree C:/proj/main/.overseer/worktrees/det\n"
        "HEAD 3333333333333333333333333333333333333333\n"
        "detached\n"
        "prunable gitdir file points to non-existent location\n";
    Vec<WorktreeEntry> list = {};
    worktree_parse_list(sample, (u32)strlen(sample), &list);
    CHECK(list.count == 3);
    CHECK(!strcmp(list.data[0].path, "C:/proj/main"));
    CHECK(!strcmp(list.data[0].branch, "refs/heads/dev"));
    CHECK(!list.data[0].locked && !list.data[0].detached && !list.data[0].prunable);
    CHECK(!strcmp(list.data[1].path, "C:/proj/main/.overseer/worktrees/feat-a"));
    CHECK(list.data[1].locked && !list.data[1].prunable);
    CHECK(list.data[2].detached && list.data[2].prunable && !list.data[2].branch[0]);
    vec_free(&list);

    char msg[256];
    WorktreeCleanResult r = {};
    r.no_git = true;
    worktree_clean_summary(&r, msg, sizeof(msg));
    CHECK(strstr(msg, "git not found"));

    r = {};
    r.repos_checked = 1;
    r.worktrees_found = 5;
    r.removed = 2;
    r.kept_dirty = 1;
    r.kept_unpushed = 1;
    r.kept_recent = 1;
    worktree_clean_summary(&r, msg, sizeof(msg));
    if (g_verbose) printf("summary: %s\n", msg);
    CHECK(strstr(msg, "Removed 2 worktrees"));
    CHECK(strstr(msg, "3 kept: 1 uncommitted, 1 unpushed, 1 < 24h"));

    r.removed = 0;
    worktree_clean_summary(&r, msg, sizeof(msg));
    CHECK(strstr(msg, "No stale worktrees to remove"));
}

TEST(test_worktree_clean_rules, "worktrees: cleanup respects 24h age, uncommitted, unpushed, locked, protected") {
    char exe[1024];
    if (!proc_find_exe("git.exe", nullptr, exe, sizeof(exe))) {
        if (g_verbose) printf("git not found: skipped\n");
        return;
    }
    char base_dir[PATH_CAP], remote[PATH_CAP], repo[PATH_CAP], path[PATH_CAP], err[256];
    test_temp_path8("wt-clean", base_dir, sizeof(base_dir));
    snprintf(remote, sizeof(remote), "%s\\remote.git", base_dir);
    snprintf(repo, sizeof(repo), "%s\\repo", base_dir);
    CHECK(dir_create_all(remote) && dir_create_all(repo));

    const char* bare_init[] = { "init", "--bare", "-q" };
    CHECK(git(exe, remote, bare_init, ARRAY_COUNT(bare_init)));

    const char* init[] = { "-c", "init.defaultBranch=dev", "init", "-q" };
    const char* add_all[] = { "add", "." };
    const char* commit1[] = { "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false", "commit", "-q", "-m", "init" };
    const char* add_remote[] = { "remote", "add", "origin", remote };
    const char* push_dev[] = { "push", "-q", "-u", "origin", "dev" };
    snprintf(path, sizeof(path), "%s\\.gitignore", repo);
    CHECK(fs_write_atomic(path, "build/\n", 7, err, sizeof(err)));
    snprintf(path, sizeof(path), "%s\\a.txt", repo);
    CHECK(fs_write_atomic(path, "v1\n", 3, err, sizeof(err)));
    CHECK(git(exe, repo, init, ARRAY_COUNT(init)) &&
          git(exe, repo, add_all, ARRAY_COUNT(add_all)) &&
          git(exe, repo, commit1, ARRAY_COUNT(commit1)) &&
          git(exe, repo, add_remote, ARRAY_COUNT(add_remote)) &&
          git(exe, repo, push_dev, ARRAY_COUNT(push_dev)));

    auto make_wt = [&](const char* name, char* wt_out, u32 cap) -> bool {
        snprintf(wt_out, cap, "%s\\.overseer\\worktrees\\%s", repo, name);
        const char* args[] = { "worktree", "add", "-q", "-b", name, wt_out, "dev" };
        return git(exe, repo, args, ARRAY_COUNT(args));
    };

    char wt_empty[PATH_CAP], wt_pushed[PATH_CAP], wt_unpushed[PATH_CAP];
    char wt_dirty_mod[PATH_CAP], wt_dirty_untr[PATH_CAP], wt_locked[PATH_CAP], wt_prot[PATH_CAP];
    CHECK(make_wt("wt-empty", wt_empty, sizeof(wt_empty)));
    CHECK(make_wt("wt-pushed", wt_pushed, sizeof(wt_pushed)));
    CHECK(make_wt("wt-unpushed", wt_unpushed, sizeof(wt_unpushed)));
    CHECK(make_wt("wt-dirty-mod", wt_dirty_mod, sizeof(wt_dirty_mod)));
    CHECK(make_wt("wt-dirty-untr", wt_dirty_untr, sizeof(wt_dirty_untr)));
    CHECK(make_wt("wt-locked", wt_locked, sizeof(wt_locked)));
    CHECK(make_wt("wt-prot", wt_prot, sizeof(wt_prot)));

    // Ignored build output in wt-empty must not block removal.
    snprintf(path, sizeof(path), "%s\\build\\out.obj", wt_empty);
    CHECK(fs_write_atomic(path, "obj", 3, err, sizeof(err)));

    // Commit and push wt-pushed (not merged into dev, but safely on origin/wt-pushed).
    snprintf(path, sizeof(path), "%s\\p.txt", wt_pushed);
    CHECK(fs_write_atomic(path, "pushed\n", 7, err, sizeof(err)));
    const char* push_wt[] = { "push", "-q", "-u", "origin", "wt-pushed" };
    CHECK(git(exe, wt_pushed, add_all, ARRAY_COUNT(add_all)) &&
          git(exe, wt_pushed, commit1, ARRAY_COUNT(commit1)) &&
          git(exe, wt_pushed, push_wt, ARRAY_COUNT(push_wt)));

    // Commit on wt-unpushed without pushing.
    snprintf(path, sizeof(path), "%s\\u.txt", wt_unpushed);
    CHECK(fs_write_atomic(path, "local\n", 6, err, sizeof(err)));
    CHECK(git(exe, wt_unpushed, add_all, ARRAY_COUNT(add_all)) &&
          git(exe, wt_unpushed, commit1, ARRAY_COUNT(commit1)));

    // Uncommitted edits (modified tracked file + untracked file).
    snprintf(path, sizeof(path), "%s\\a.txt", wt_dirty_mod);
    CHECK(fs_write_atomic(path, "modified\n", 9, err, sizeof(err)));
    snprintf(path, sizeof(path), "%s\\new.txt", wt_dirty_untr);
    CHECK(fs_write_atomic(path, "untracked\n", 10, err, sizeof(err)));

    // Locked worktree.
    const char* lock_wt[] = { "worktree", "lock", wt_locked };
    CHECK(git(exe, repo, lock_wt, ARRAY_COUNT(lock_wt)));

    // Pass duplicate roots to check repo deduplication; protect wt_prot as if added as a project.
    const char* roots[] = { repo, repo };
    const char* keep_roots[] = { repo, wt_prot };

    // Run 1: right now (< 24h old) -> nothing removed.
    WorktreeCleanOpts opts = {};
    opts.roots = roots;
    opts.root_count = ARRAY_COUNT(roots);
    opts.keep_roots = keep_roots;
    opts.keep_root_count = ARRAY_COUNT(keep_roots);
    opts.min_age_ms = WORKTREE_CLEAN_MIN_AGE_MS;
    WorktreeCleanResult res = {};
    worktree_clean_projects(&opts, &res);
    CHECKF(res.repos_checked == 1, "repos_checked=%u", res.repos_checked);
    CHECKF(res.worktrees_found == 6, "worktrees_found=%u", res.worktrees_found);
    CHECKF(res.removed == 0 && res.kept_locked == 1 && res.kept_recent == 5,
           "removed=%u locked=%u recent=%u", res.removed, res.kept_locked, res.kept_recent);
    CHECK(path_is_dir(wt_empty) && path_is_dir(wt_pushed) && path_is_dir(wt_prot));

    // Run 2: 25 hours later -> wt-empty and wt-pushed removed; dirty / unpushed / locked / protected kept.
    opts.now_ms = test_now_utc_ms() + 25ULL * 60ULL * 60ULL * 1000ULL;
    worktree_clean_projects(&opts, &res);
    CHECKF(res.repos_checked == 1, "repos_checked=%u", res.repos_checked);
    CHECKF(res.removed == 2, "removed=%u", res.removed);
    CHECKF(res.kept_dirty == 2, "kept_dirty=%u", res.kept_dirty);
    CHECKF(res.kept_unpushed == 1, "kept_unpushed=%u", res.kept_unpushed);
    CHECKF(res.kept_locked == 1, "kept_locked=%u", res.kept_locked);
    CHECKF(res.kept_recent == 0 && res.failed == 0, "recent=%u failed=%u", res.kept_recent, res.failed);
    CHECK(!path_is_dir(wt_empty) && !path_is_dir(wt_pushed));
    CHECK(path_is_dir(wt_unpushed) && path_is_dir(wt_dirty_mod) && path_is_dir(wt_dirty_untr) &&
          path_is_dir(wt_locked) && path_is_dir(wt_prot) && path_is_dir(repo));
}

TEST(test_worktree_clean_local_and_submodules, "worktrees: local-only repo, merged branches, and submodules") {
    char exe[1024];
    if (!proc_find_exe("git.exe", nullptr, exe, sizeof(exe))) {
        if (g_verbose) printf("git not found: skipped\n");
        return;
    }
    char base_dir[PATH_CAP], sub[PATH_CAP], repo[PATH_CAP], path[PATH_CAP], err[256];
    test_temp_path8("wt-submod", base_dir, sizeof(base_dir));
    snprintf(sub, sizeof(sub), "%s\\sub", base_dir);
    snprintf(repo, sizeof(repo), "%s\\repo", base_dir);
    CHECK(dir_create_all(sub) && dir_create_all(repo));

    const char* init_dev[] = { "-c", "init.defaultBranch=dev", "init", "-q" };
    const char* add_all[] = { "add", "." };
    const char* commit[] = { "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false", "commit", "-q", "-m", "c" };
    snprintf(path, sizeof(path), "%s\\s.txt", sub);
    CHECK(fs_write_atomic(path, "s\n", 2, err, sizeof(err)));
    CHECK(git(exe, sub, init_dev, ARRAY_COUNT(init_dev)) &&
          git(exe, sub, add_all, ARRAY_COUNT(add_all)) &&
          git(exe, sub, commit, ARRAY_COUNT(commit)));

    snprintf(path, sizeof(path), "%s\\a.txt", repo);
    CHECK(fs_write_atomic(path, "a\n", 2, err, sizeof(err)));
    const char* sub_add[] = { "-c", "protocol.file.allow=always", "submodule", "add", "-q", sub, "sub" };
    CHECK(git(exe, repo, init_dev, ARRAY_COUNT(init_dev)) &&
          git(exe, repo, add_all, ARRAY_COUNT(add_all)) &&
          git(exe, repo, sub_add, ARRAY_COUNT(sub_add)) &&
          git(exe, repo, commit, ARRAY_COUNT(commit)));

    char wt_clean_sub[PATH_CAP], wt_dirty_sub[PATH_CAP], wt_unmerged[PATH_CAP];
    snprintf(wt_clean_sub, sizeof(wt_clean_sub), "%s\\.overseer\\worktrees\\clean-sub", repo);
    snprintf(wt_dirty_sub, sizeof(wt_dirty_sub), "%s\\.overseer\\worktrees\\dirty-sub", repo);
    snprintf(wt_unmerged, sizeof(wt_unmerged), "%s\\.overseer\\worktrees\\unmerged", repo);
    const char* w1[] = { "worktree", "add", "-q", "-b", "clean-sub", wt_clean_sub, "dev" };
    const char* w2[] = { "worktree", "add", "-q", "-b", "dirty-sub", wt_dirty_sub, "dev" };
    const char* w3[] = { "worktree", "add", "-q", "-b", "unmerged", wt_unmerged, "dev" };
    const char* sub_init[] = { "-c", "protocol.file.allow=always", "submodule", "update", "-q", "--init" };
    CHECK(git(exe, repo, w1, ARRAY_COUNT(w1)) && git(exe, wt_clean_sub, sub_init, ARRAY_COUNT(sub_init)));
    CHECK(git(exe, repo, w2, ARRAY_COUNT(w2)) && git(exe, wt_dirty_sub, sub_init, ARRAY_COUNT(sub_init)));
    CHECK(git(exe, repo, w3, ARRAY_COUNT(w3)));

    // Dirty submodule inside wt_dirty_sub must keep it.
    snprintf(path, sizeof(path), "%s\\sub\\extra.txt", wt_dirty_sub);
    CHECK(fs_write_atomic(path, "dirty\n", 6, err, sizeof(err)));

    // Local unmerged commit inside wt_unmerged must keep it.
    snprintf(path, sizeof(path), "%s\\m.txt", wt_unmerged);
    CHECK(fs_write_atomic(path, "m\n", 2, err, sizeof(err)));
    CHECK(git(exe, wt_unmerged, add_all, ARRAY_COUNT(add_all)) &&
          git(exe, wt_unmerged, commit, ARRAY_COUNT(commit)));

    const char* roots[] = { repo };
    WorktreeCleanOpts opts = {};
    opts.roots = roots;
    opts.root_count = 1;
    opts.min_age_ms = WORKTREE_CLEAN_MIN_AGE_MS;
    opts.now_ms = test_now_utc_ms() + 25ULL * 60ULL * 60ULL * 1000ULL;

    WorktreeCleanResult res = {};
    worktree_clean_projects(&opts, &res);
    CHECKF(res.removed == 1 && res.branches_deleted == 1, "removed=%u branches=%u", res.removed, res.branches_deleted);
    CHECKF(res.kept_dirty == 1 && res.kept_unpushed == 1 && res.failed == 0,
           "dirty=%u unpushed=%u failed=%u", res.kept_dirty, res.kept_unpushed, res.failed);
    CHECK(!path_is_dir(wt_clean_sub) && path_is_dir(wt_dirty_sub) && path_is_dir(wt_unmerged));

    // Once merged into dev locally, wt_unmerged has no remaining unmerged commits and can be removed.
    const char* merge[] = { "merge", "-q", "--ff-only", "unmerged" };
    CHECK(git(exe, repo, merge, ARRAY_COUNT(merge)));
    worktree_clean_projects(&opts, &res);
    CHECKF(res.removed == 1 && res.branches_deleted == 1 && res.kept_dirty == 1,
           "removed=%u branches=%u dirty=%u", res.removed, res.branches_deleted, res.kept_dirty);
    CHECK(!path_is_dir(wt_unmerged) && path_is_dir(wt_dirty_sub));
}

TEST(test_worktree_dir_size_delete, "worktrees: folder size and delete keep .git, never follow junctions") {
    char base_dir[PATH_CAP], wt[PATH_CAP], outside[PATH_CAP], path[PATH_CAP], err[256];
    test_temp_path8("wt-files", base_dir, sizeof(base_dir));
    snprintf(wt, sizeof(wt), "%s\\wt", base_dir);
    snprintf(outside, sizeof(outside), "%s\\outside", base_dir);
    CHECK(dir_create_all(wt) && dir_create_all(outside));
    snprintf(path, sizeof(path), "%s\\.git", wt);
    CHECK(fs_write_atomic(path, "gitdir: x\n", 10, err, sizeof(err)));
    snprintf(path, sizeof(path), "%s\\a.txt", wt);
    CHECK(fs_write_atomic(path, "12345", 5, err, sizeof(err)));
    snprintf(path, sizeof(path), "%s\\build\\deep\\b.bin", wt);
    CHECK(fs_write_atomic(path, "1234567890", 10, err, sizeof(err)));
    snprintf(path, sizeof(path), "%s\\ro.txt", wt);
    CHECK(fs_write_atomic(path, "ro", 2, err, sizeof(err)));
    wchar_t w[PATH_CAP];
    CHECK(path_wide_long(path, w, PATH_CAP) && SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY));
    snprintf(path, sizeof(path), "%s\\keep.txt", outside);
    CHECK(fs_write_atomic(path, "outside!", 8, err, sizeof(err)));

    // A junction to a folder outside: neither counted nor emptied.
    char cmd_exe[PATH_CAP], link[PATH_CAP];
    const UINT sn = GetSystemDirectoryA(cmd_exe, sizeof(cmd_exe));
    CHECK(sn > 0 && sn < sizeof(cmd_exe));
    str_append(cmd_exe, sizeof(cmd_exe), "\\cmd.exe");
    snprintf(link, sizeof(link), "%s\\link", wt);
    const char* mk[] = { "/c", "mklink", "/J", link, outside };
    const bool have_link = git(cmd_exe, base_dir, mk, ARRAY_COUNT(mk)) && path_is_dir(link);
    CHECK(have_link);

    bool complete = false;
    const u64 size = worktree_dir_size(wt, nullptr, &complete);
    CHECKF(complete && size == 10 + 5 + 10 + 2, "size=%llu", (unsigned long long)size);

    std::atomic<bool> stop{ true };
    worktree_dir_size(wt, &stop, &complete);
    CHECK(!complete);

    u64 deleted = 0;
    CHECK(worktree_delete_contents(wt, nullptr, nullptr, nullptr, &deleted));
    CHECKF(deleted == 5 + 10 + 2, "deleted=%llu", (unsigned long long)deleted);
    snprintf(path, sizeof(path), "%s\\.git", wt);
    CHECK(path_is_file(path));
    snprintf(path, sizeof(path), "%s\\a.txt", wt);
    CHECK(!path_is_file(path));
    snprintf(path, sizeof(path), "%s\\build", wt);
    CHECK(!path_is_dir(path) && !path_is_dir(link));
    snprintf(path, sizeof(path), "%s\\keep.txt", outside);
    CHECK(path_is_file(path));
}

TEST(test_worktree_clean_scan_pick, "worktrees: scan lists candidates, remove only the picked, re-checks") {
    char exe[1024];
    if (!proc_find_exe("git.exe", nullptr, exe, sizeof(exe))) {
        if (g_verbose) printf("git not found: skipped\n");
        return;
    }
    char base_dir[PATH_CAP], repo[PATH_CAP], path[PATH_CAP], err[256];
    test_temp_path8("wt-pick", base_dir, sizeof(base_dir));
    snprintf(repo, sizeof(repo), "%s\\repo", base_dir);
    CHECK(dir_create_all(repo));
    const char* init[] = { "-c", "init.defaultBranch=dev", "init", "-q" };
    const char* add_all[] = { "add", "." };
    const char* commit[] = { "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false", "commit", "-q", "-m", "c" };
    snprintf(path, sizeof(path), "%s\\a.txt", repo);
    CHECK(fs_write_atomic(path, "a\n", 2, err, sizeof(err)));
    CHECK(git(exe, repo, init, ARRAY_COUNT(init)) && git(exe, repo, add_all, ARRAY_COUNT(add_all)) &&
          git(exe, repo, commit, ARRAY_COUNT(commit)));
    char wt_a[PATH_CAP], wt_b[PATH_CAP], wt_c[PATH_CAP];
    snprintf(wt_a, sizeof(wt_a), "%s\\.overseer\\worktrees\\aa", repo);
    snprintf(wt_b, sizeof(wt_b), "%s\\.overseer\\worktrees\\bb", repo);
    snprintf(wt_c, sizeof(wt_c), "%s\\.overseer\\worktrees\\cc", repo);
    const char* w1[] = { "worktree", "add", "-q", "-b", "aa", wt_a, "dev" };
    const char* w2[] = { "worktree", "add", "-q", "-b", "bb", wt_b, "dev" };
    const char* w3[] = { "worktree", "add", "-q", "-b", "cc", wt_c, "dev" };
    CHECK(git(exe, repo, w1, ARRAY_COUNT(w1)) && git(exe, repo, w2, ARRAY_COUNT(w2)) && git(exe, repo, w3, ARRAY_COUNT(w3)));

    const char* roots[] = { repo };
    const char* labels[] = { "My Project" };
    WorktreeCleanOpts opts = {};
    opts.roots = roots;
    opts.root_labels = labels;
    opts.root_count = 1;
    opts.min_age_ms = WORKTREE_CLEAN_MIN_AGE_MS;
    opts.now_ms = test_now_utc_ms() + 25ULL * 60ULL * 60ULL * 1000ULL;

    WorktreeScan scan = {};
    WorktreeCleanResult res = {};
    worktree_clean_scan(&opts, &scan, &res);
    CHECKF(scan.items.count == 3 && res.removed == 0, "items=%u removed=%u", scan.items.count, res.removed);
    CHECK(scan.repos.count == 1 && !strcmp(scan.repos.data[0].label, "My Project"));
    CHECK(path_is_dir(wt_a) && path_is_dir(wt_b) && path_is_dir(wt_c));
    u32 ia = ~0u, ib = ~0u;
    for (u32 i = 0; i < scan.items.count; ++i) {
        CHECK(scan.items.data[i].selected && scan.items.data[i].size == WORKTREE_SIZE_UNKNOWN);
        if (!strcmp(scan.items.data[i].name, "aa")) ia = i;
        if (!strcmp(scan.items.data[i].name, "bb")) ib = i;
    }
    CHECK(ia != ~0u && ib != ~0u);

    // Picked: aa is removed with its branch; bb got an uncommitted file after the scan and is kept; cc untouched.
    snprintf(path, sizeof(path), "%s\\new.txt", wt_b);
    CHECK(fs_write_atomic(path, "x", 1, err, sizeof(err)));
    WorktreeCleanResult rm = {};
    CHECK(ia != ~0u && worktree_clean_remove(&opts, &scan, ia, &rm, nullptr, nullptr));
    CHECK(ib != ~0u && !worktree_clean_remove(&opts, &scan, ib, &rm, nullptr, nullptr));
    CHECKF(rm.removed == 1 && rm.branches_deleted == 1 && rm.kept_dirty == 1 && rm.failed == 0 && rm.bytes_freed == 2,
           "removed=%u branches=%u dirty=%u failed=%u freed=%llu", rm.removed, rm.branches_deleted, rm.kept_dirty,
           rm.failed, (unsigned long long)rm.bytes_freed);
    CHECK(!path_is_dir(wt_a) && path_is_dir(wt_b) && path_is_dir(wt_c));
    worktree_scan_free(&scan);
}
