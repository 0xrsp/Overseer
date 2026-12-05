// Agent worktrees (worktrees.h): base-branch detection and the prompt rule.
#include "project/worktrees.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/env_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
const char* const BASES[] = { "dev", "main", "master" };     // preference order
}

void worktree_pick_base(const char* refs, u32 len, char* base, u32 cap) {
    base[0] = 0;
    u32 best = ARRAY_COUNT(BASES);
    for (u32 i = 0; i < len;) {
        u32 e = i;
        while (e < len && refs[e] != '\n') ++e;
        u32 n = e - i;
        if (n && refs[i + n - 1] == '\r') --n;
        for (u32 b = 0; b < best; ++b) {
            if (n == strlen(BASES[b]) && !memcmp(refs + i, BASES[b], n)) {
                best = b;
                break;
            }
        }
        i = e + 1;
    }
    if (best < ARRAY_COUNT(BASES)) str_copy(base, cap, BASES[best]);
}

bool worktree_base_branch(const char* root, const char* bin_dir, u32 timeout_ms, char* base, u32 cap) {
    base[0] = 0;
    char git[1024];
    if (!root || !root[0] || !env_find_git(bin_dir, git, sizeof(git))) return false;
    Vec<char> cmd = {};
    cmdline_arg(&cmd, git);
    cmdline_arg(&cmd, "--no-optional-locks");
    cmdline_arg(&cmd, "-C");
    cmdline_arg(&cmd, root);
    cmdline_arg(&cmd, "for-each-ref");
    cmdline_arg(&cmd, "--format=%(refname:short)");
    for (const char* b : BASES) {
        char ref[64];
        snprintf(ref, sizeof(ref), "refs/heads/%s", b);
        cmdline_arg(&cmd, ref);
    }
    vec_push(&cmd, '\0');
    static const char* const ENV[] = { "GIT_OPTIONAL_LOCKS=0", "GIT_TERMINAL_PROMPT=0", "LC_ALL=C" };
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.cwd = root;
    o.env = ENV;
    o.env_count = ARRAY_COUNT(ENV);
    o.flags = PROC_STDERR_SEPARATE;
    o.head_cap = o.tail_cap = 4096;     // "dev/..." branches are listed too; only exact names count
    Proc* p = (Proc*)calloc(1, sizeof(Proc));
    char err[256];
    bool ok = false;
    Vec<char> out = {};
    if (p && proc_spawn(p, &o, err, sizeof(err))) {
        i32 code = -1;
        if (proc_wait(p, timeout_ms, &code) && proc_wait_output(p, 500) && code == 0) {
            proc_take(p, &out);
            ok = true;
        }
        proc_close(p);
    }
    free(p);
    vec_free(&cmd);
    if (ok) worktree_pick_base(out.data, out.count, base, cap);
    vec_free(&out);
    return ok;
}

void worktree_rule_text(const char* root, const char* base, const char* heading, Vec<char>* out) {
    char dir[1024];
    str_copy(dir, sizeof(dir), root ? root : "");
    for (char* p = dir; *p; ++p)
        if (*p == '\\') *p = '/';
    u32 n = (u32)strlen(dir);
    while (n && dir[n - 1] == '/') dir[--n] = 0;
    const bool has_base = base && base[0];
    buf_printf(out, "%s Worktrees\n\n", heading);
    buf_printf(out, "Make code changes in a git worktree of your own, never in the project folder's checkout (the user "
                    "works there):\n");
    buf_printf(out, "- Before your first change to the project's files, create the worktree from the project folder: "
                    "`git worktree add -b <name> .overseer/worktrees/<name>%s%s`, with a short kebab-case <name> for the "
                    "task (pick another one if it is taken).%s\n",
               has_base ? " " : "", has_base ? base : "",
               has_base ? "" : " The repository has no dev, main or master branch, so it starts from the current branch.");
    buf_printf(out, "- Keep `.overseer/` out of git: append the line `.overseer/` to the file that `git rev-parse "
                    "--git-path info/exclude` names unless it is there already (don't edit .gitignore for this).\n");
    buf_printf(out, "- Then work only in the worktree: absolute paths under %s/.overseer/worktrees/<name> for the file "
                    "tools, that folder as the shell's working directory for builds, tests and git. If the project folder "
                    "is a subfolder of the repository, use the same subfolder inside the worktree.\n", dir);
    buf_printf(out, "- Later changes in this conversation go to the same worktree. Commit there as the instructions say; "
                    "don't merge, push or remove the worktree unless the user asks. When you finish, name the branch and "
                    "the folder. Subagents you start get the worktree folder to work in.\n");
    buf_printf(out, "- Skip this when you change no files (questions, reviews, plans) or when the user asks you to work "
                    "in the project folder directly.\n");
}
