// Automatic cleanup of stale linked git worktrees across projects (project/worktrees.h).
#include "project/worktrees.h"
#include "project/env_info.h"
#include "zc/fileio.h"
#include "zc/proc.h"
#include "zc/str.h"
#include <windows.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 DEFAULT_GIT_TIMEOUT_MS = 15000;
constexpr u32 REMOVE_MIN_TIMEOUT_MS = 60000;

struct PathItem {
    char path[1024];
};

bool is_drive_abs(const char* p) {
    return p && isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
}

// Normalizes a Windows drive-letter absolute path: '/' -> '\\', resolves 8.3 short names when the path exists,
// strips trailing '\\' (keeps "C:\\"). Rejects empty, relative, UNC ("\\\\...") and device ("\\\\.\\...") paths.
bool norm_drive_path(const char* in, char* out, u32 cap) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!is_drive_abs(in)) return false;
    char tmp[1024];
    u32 n = 0;
    for (const char* p = in; *p; ++p) {
        char c = *p == '/' ? '\\' : *p;
        if (c == '\\' && n > 0 && tmp[n - 1] == '\\') continue;
        if (n + 1 >= sizeof(tmp)) return false;
        tmp[n++] = c;
    }
    while (n > 3 && tmp[n - 1] == '\\') --n;
    tmp[n] = 0;
    if (n < 3) return false;

    wchar_t w_in[1088], w_long[1088];
    if (path_wide_long(tmp, w_in, ARRAY_COUNT(w_in))) {
        const DWORD ln = GetLongPathNameW(w_in, w_long, ARRAY_COUNT(w_long));
        if (ln > 0 && ln < ARRAY_COUNT(w_long)) {
            const wchar_t* src = w_long;
            if (!wcsncmp(src, L"\\\\?\\", 4) && iswalpha(src[4]) && src[5] == L':') src += 4;
            char long8[1024];
            if (utf8_from_wide_trunc(long8, sizeof(long8), src) && is_drive_abs(long8)) {
                u32 m = (u32)strlen(long8);
                while (m > 3 && long8[m - 1] == '\\') long8[--m] = 0;
                if (m + 1 <= cap) {
                    memcpy(out, long8, m + 1);
                    return true;
                }
            }
        }
    }
    if (n + 1 > cap) return false;
    memcpy(out, tmp, n + 1);
    return true;
}

bool path_is_ancestor_i(const char* anc, const char* child) {
    const u32 an = (u32)strlen(anc);
    const u32 cn = (u32)strlen(child);
    if (!an || cn < an) return false;
    for (u32 i = 0; i < an; ++i)
        if (tolower((unsigned char)anc[i]) != tolower((unsigned char)child[i])) return false;
    if (cn == an) return true;
    return anc[an - 1] == '\\' || child[an] == '\\';
}

bool is_protected_root(const char* wt_norm, const Vec<PathItem>& keep) {
    for (u32 i = 0; i < keep.count; ++i)
        if (path_is_ancestor_i(wt_norm, keep.data[i].path)) return true;
    return false;
}

void add_path(Vec<PathItem>* list, const char* norm) {
    PathItem it = {};
    str_copy(it.path, sizeof(it.path), norm);
    vec_push(list, it);
}

u64 filetime_to_unix_ms(FILETIME ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    constexpr u64 EPOCH_DIFF = 116444736000000000ULL;
    if (u.QuadPart < EPOCH_DIFF) return 0;
    return (u.QuadPart - EPOCH_DIFF) / 10000ULL;
}

u64 now_utc_ms() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return filetime_to_unix_ms(ft);
}

void stat_newest_ms(const char* path8, u64* newest) {
    wchar_t w[1088];
    if (!path_wide_long(path8, w, ARRAY_COUNT(w))) return;
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &d)) return;
    const u64 c = filetime_to_unix_ms(d.ftCreationTime);
    const u64 m = filetime_to_unix_ms(d.ftLastWriteTime);
    if (c > *newest) *newest = c;
    if (m > *newest) *newest = m;
}

// Verifies `wt_norm` is a real directory (not a reparse point) with a regular `.git` file (not a directory/link).
bool is_real_linked_worktree_dir(const char* wt_norm) {
    wchar_t w[1088];
    if (!path_wide_long(wt_norm, w, ARRAY_COUNT(w))) return false;
    const DWORD da = GetFileAttributesW(w);
    if (da == INVALID_FILE_ATTRIBUTES) return false;
    if (!(da & FILE_ATTRIBUTE_DIRECTORY) || (da & FILE_ATTRIBUTE_REPARSE_POINT)) return false;

    char dotgit[1088];
    if (!path_join(dotgit, sizeof(dotgit), wt_norm, ".git")) return false;
    if (!path_wide_long(dotgit, w, ARRAY_COUNT(w))) return false;
    const DWORD fa = GetFileAttributesW(w);
    if (fa == INVALID_FILE_ATTRIBUTES) return false;
    if ((fa & FILE_ATTRIBUTE_DIRECTORY) || (fa & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    return true;
}

// Parses `<wt>/.git` ("gitdir: <path>") into a normalized drive-letter absolute path.
bool read_worktree_gitdir(const char* wt_norm, char* out, u32 cap) {
    out[0] = 0;
    char dotgit[1088];
    if (!path_join(dotgit, sizeof(dotgit), wt_norm, ".git")) return false;
    char buf[2048];
    const u32 n = file_read_head(dotgit, buf, sizeof(buf));
    if (n == ~0u || n < 7) return false;
    const char* p = buf;
    if (strncmp(p, "gitdir:", 7) != 0) return false;
    p += 7;
    while (*p == ' ' || *p == '\t') ++p;
    const char* end = p;
    while (*end && *end != '\r' && *end != '\n') ++end;
    while (end > p && (end[-1] == ' ' || end[-1] == '\t')) --end;
    if (end == p) return false;

    char raw[1024];
    const u32 rlen = (u32)(end - p);
    if (rlen >= sizeof(raw)) return false;
    memcpy(raw, p, rlen);
    raw[rlen] = 0;

    if (is_drive_abs(raw)) return norm_drive_path(raw, out, cap);
    if (raw[0] == '\\' || raw[0] == '/') return false;      // reject UNC / root-relative

    // Relative gitdir (e.g. git with worktree.useRelativePaths=true): resolve lexically against wt_norm.
    char joined[1088];
    if (!path_join(joined, sizeof(joined), wt_norm, raw)) return false;
    for (char* c = joined; *c; ++c)
        if (*c == '/') *c = '\\';
    wchar_t w_in[1088], w_full[1088];
    if (!wide_from_utf8_trunc(w_in, ARRAY_COUNT(w_in), joined)) return false;
    const DWORD fn = GetFullPathNameW(w_in, ARRAY_COUNT(w_full), w_full, nullptr);
    if (!fn || fn >= ARRAY_COUNT(w_full)) return false;
    char full8[1088];
    if (!utf8_from_wide_trunc(full8, sizeof(full8), w_full)) return false;
    return norm_drive_path(full8, out, cap);
}

// Newest activity timestamp (Unix ms) across the worktree root, `.git` pointer, and gitdir metadata.
// Read BEFORE running git in the worktree so our own checks never affect age.
u64 worktree_last_touch_ms(const char* wt_norm, const char* gitdir) {
    u64 newest = 0;
    stat_newest_ms(wt_norm, &newest);
    char p[1088];
    if (path_join(p, sizeof(p), wt_norm, ".git")) stat_newest_ms(p, &newest);
    if (gitdir && gitdir[0]) {
        stat_newest_ms(gitdir, &newest);
        static const char* const META[] = { "gitdir", "HEAD", "index", "commondir", "logs\\HEAD" };
        for (const char* m : META)
            if (path_join(p, sizeof(p), gitdir, m)) stat_newest_ms(p, &newest);
    }
    return newest;
}

bool has_in_progress_git_op(const char* gitdir) {
    if (!gitdir || !gitdir[0]) return false;
    static const char* const OPS[] = {
        "MERGE_HEAD", "REBASE_HEAD", "rebase-merge", "rebase-apply", "CHERRY_PICK_HEAD", "REVERT_HEAD", "BISECT_LOG",
    };
    char p[1088];
    wchar_t w[1088];
    for (const char* name : OPS) {
        if (!path_join(p, sizeof(p), gitdir, name)) continue;
        if (path_wide_long(p, w, ARRAY_COUNT(w)) && GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) return true;
    }
    return false;
}

bool run_git(const char* git_exe, const char* cwd, const char* const* args, u32 arg_count, u32 timeout_ms,
             std::atomic<bool>* cancel, ProcResult* res) {
    static const char* const ENV[] = { "GIT_OPTIONAL_LOCKS=0", "GIT_TERMINAL_PROMPT=0", "LC_ALL=C" };
    ProcOpts o = {};
    o.exe = git_exe;
    o.args = args;
    o.arg_count = arg_count;
    o.search = PROC_SEARCH_SYSTEM;
    o.cwd = cwd;
    o.env = ENV;
    o.env_count = ARRAY_COUNT(ENV);
    o.timeout_ms = timeout_ms;
    o.cancel = cancel;
    o.stdout_keep = 512 * 1024;
    o.stderr_keep = 64 * 1024;
    return proc_run(&o, res);
}

bool worktree_is_clean(const char* git_exe, const char* wt_norm, u32 timeout_ms, std::atomic<bool>* cancel) {
    const char* args[] = {
        "-c", "core.fsmonitor=false", "-c", "core.quotepath=false",
        "--no-optional-locks", "-C", wt_norm,
        "status", "--porcelain=v1", "--ignore-submodules=none",
    };
    ProcResult r = {};
    const bool ok = run_git(git_exe, wt_norm, args, ARRAY_COUNT(args), timeout_ms, cancel, &r);
    bool clean = false;
    if (ok && r.exit_code == 0) {
        clean = true;
        for (u32 i = 0; i < r.out.count; ++i) {
            const char c = r.out.data[i];
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                clean = false;
                break;
            }
        }
    }
    proc_result_free(&r);
    return clean;
}

// True when `s` trims to an exact integer value of 0.
bool parse_zero_count(const char* s, u32 len) {
    u32 i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    u32 j = len;
    while (j > i && (s[j - 1] == ' ' || s[j - 1] == '\t' || s[j - 1] == '\r' || s[j - 1] == '\n')) --j;
    if (i == j) return false;
    for (u32 k = i; k < j; ++k)
        if (s[k] != '0') return false;
    return true;
}

bool is_ancestor_of(const char* git_exe, const char* main_path, const char* commit_oid, const char* target_oid,
                    u32 timeout_ms, std::atomic<bool>* cancel) {
    if (!commit_oid[0] || !target_oid[0]) return false;
    if (!strcmp(commit_oid, target_oid)) return true;
    const char* args[] = { "--no-optional-locks", "-C", main_path, "merge-base", "--is-ancestor", commit_oid, target_oid };
    ProcResult r = {};
    const bool ok = run_git(git_exe, main_path, args, ARRAY_COUNT(args), timeout_ms, cancel, &r);
    const bool anc = ok && r.exit_code == 0;
    proc_result_free(&r);
    return anc;
}

// True when every commit on the worktree's HEAD is either reachable from a remote ref (`refs/remotes/*`)
// or already an ancestor of the main checkout's HEAD / a base branch (dev / main / master, excluding the worktree's own branch).
bool worktree_has_no_unpushed_commits(const char* git_exe, const WorktreeRepo* repo, const WorktreeEntry* e,
                                      const char* wt_norm, u32 timeout_ms, std::atomic<bool>* cancel) {
    if (!e->head[0]) return false;

    // 1. Pushed to any remote?
    {
        const char* args[] = { "--no-optional-locks", "-C", wt_norm, "rev-list", "--count", "HEAD", "--not", "--remotes" };
        ProcResult r = {};
        const bool ok = run_git(git_exe, wt_norm, args, ARRAY_COUNT(args), timeout_ms, cancel, &r);
        const bool pushed = ok && r.exit_code == 0 && parse_zero_count(r.out.data, r.out.count);
        proc_result_free(&r);
        if (pushed) return true;
    }

    // 2. Already in the main checkout's HEAD (skip if same branch ref)?
    if (repo->main_head[0] && (!e->branch[0] || !repo->main_branch[0] || strcmp(e->branch, repo->main_branch) != 0)) {
        if (is_ancestor_of(git_exe, repo->main_path, e->head, repo->main_head, timeout_ms, cancel)) return true;
    }

    // 3. Already in a base branch (dev / main / master), excluding the worktree's own branch?
    for (u32 i = 0; i < repo->base_count; ++i) {
        if (e->branch[0] && !strcmp(e->branch, repo->base_names[i])) continue;
        if (is_ancestor_of(git_exe, repo->main_path, e->head, repo->base_oids[i], timeout_ms, cancel)) return true;
    }
    return false;
}

void fetch_base_refs(const char* git_exe, WorktreeRepo* repo, u32 timeout_ms, std::atomic<bool>* cancel) {
    repo->base_count = 0;
    const char* args[] = {
        "--no-optional-locks", "-C", repo->main_path, "for-each-ref",
        "--format=%(refname) %(objectname)",
        "refs/heads/dev", "refs/heads/main", "refs/heads/master",
    };
    ProcResult r = {};
    if (run_git(git_exe, repo->main_path, args, ARRAY_COUNT(args), timeout_ms, cancel, &r) && r.exit_code == 0) {
        const char* s = r.out.data;
        const u32 len = r.out.count;
        for (u32 i = 0; i < len && repo->base_count < ARRAY_COUNT(repo->base_names);) {
            u32 e = i;
            while (e < len && s[e] != '\n') ++e;
            u32 n = e - i;
            if (n && s[i + n - 1] == '\r') --n;
            const char* line = s + i;
            const char* sp = (const char*)memchr(line, ' ', n);
            if (sp && sp > line && (u32)(line + n - sp - 1) > 0) {
                const u32 b = repo->base_count++;
                const u32 nlen = (u32)(sp - line);
                const u32 olen = (u32)(line + n - sp - 1);
                snprintf(repo->base_names[b], sizeof(repo->base_names[b]), "%.*s", (int)nlen, line);
                snprintf(repo->base_oids[b], sizeof(repo->base_oids[b]), "%.*s", (int)olen, sp + 1);
            }
            i = e + 1;
        }
    }
    proc_result_free(&r);
}

bool is_base_branch_short(const char* name) {
    return !strcmp(name, "dev") || !strcmp(name, "main") || !strcmp(name, "master");
}

// Removes a worktree whose files were already deleted (all but its `.git` file): the missing tracked files make it
// "dirty" to git, so a single `--force` (still refused for a locked worktree).
bool git_remove_worktree(const char* git_exe, const char* main_path, const char* wt_norm, u32 timeout_ms,
                         std::atomic<bool>* cancel) {
    const u32 rm_timeout = timeout_ms > REMOVE_MIN_TIMEOUT_MS ? timeout_ms : REMOVE_MIN_TIMEOUT_MS;
    const char* args[] = { "--no-optional-locks", "-C", main_path, "worktree", "remove", "--force", "--", wt_norm };
    ProcResult r = {};
    const bool ok = run_git(git_exe, main_path, args, ARRAY_COUNT(args), rm_timeout, cancel, &r) && r.exit_code == 0;
    proc_result_free(&r);
    return ok;
}

bool try_delete_merged_branch(const char* git_exe, const char* main_path, const char* full_ref, u32 timeout_ms,
                              std::atomic<bool>* cancel) {
    if (!full_ref || strncmp(full_ref, "refs/heads/", 11) != 0) return false;
    const char* short_name = full_ref + 11;
    if (!short_name[0] || is_base_branch_short(short_name)) return false;
    const char* args[] = { "--no-optional-locks", "-C", main_path, "branch", "-d", "--", short_name };
    ProcResult r = {};
    const bool ok = run_git(git_exe, main_path, args, ARRAY_COUNT(args), timeout_ms, cancel, &r) && r.exit_code == 0;
    proc_result_free(&r);
    return ok;
}

void append_kept_reasons(const WorktreeCleanResult* r, char* out, u32 cap) {
    const u32 kept = r->kept_recent + r->kept_dirty + r->kept_unpushed + r->kept_locked;
    if (!kept) return;
    char buf[160];
    snprintf(buf, sizeof(buf), " (%u kept: ", kept);
    str_append(out, cap, buf);
    bool any = false;
    auto add = [&](u32 n, const char* label) {
        if (!n) return;
        snprintf(buf, sizeof(buf), "%s%u %s", any ? ", " : "", n, label);
        str_append(out, cap, buf);
        any = true;
    };
    add(r->kept_dirty, "uncommitted");
    add(r->kept_unpushed, "unpushed");
    add(r->kept_recent, "< 24h");
    add(r->kept_locked, "locked");
    str_append(out, cap, ")");
}
enum Verdict : u8 { V_OK, V_RECENT, V_DIRTY, V_UNPUSHED, V_LOCKED, V_CANCELLED };

bool is_cancelled(const WorktreeCleanOpts* o) { return o->cancel && o->cancel->load(); }

u32 git_timeout(const WorktreeCleanOpts* o) { return o->timeout_ms ? o->timeout_ms : DEFAULT_GIT_TIMEOUT_MS; }

// Every added project root plus the scanned roots, normalized: never deleted, nor a worktree containing one.
void build_keep(const WorktreeCleanOpts* opts, Vec<PathItem>* keep) {
    char norm[1024];
    for (u32 i = 0; i < opts->keep_root_count; ++i)
        if (opts->keep_roots && opts->keep_roots[i] && norm_drive_path(opts->keep_roots[i], norm, sizeof(norm))) add_path(keep, norm);
    for (u32 i = 0; i < opts->root_count; ++i)
        if (opts->roots[i] && norm_drive_path(opts->roots[i], norm, sizeof(norm))) add_path(keep, norm);
}

// `git worktree list --porcelain` of the repository containing `dir` (entry 0 = the main worktree).
bool list_worktrees(const char* git_exe, const char* dir, u32 timeout_ms, std::atomic<bool>* cancel, Vec<WorktreeEntry>* out) {
    const char* args[] = {
        "-c", "core.fsmonitor=false", "-c", "core.quotepath=false",
        "--no-optional-locks", "-C", dir, "worktree", "list", "--porcelain",
    };
    ProcResult r = {};
    const bool ok = run_git(git_exe, dir, args, ARRAY_COUNT(args), timeout_ms, cancel, &r) && r.exit_code == 0;
    if (ok) worktree_parse_list(r.out.data, r.out.count, out);
    else out->count = 0;
    proc_result_free(&r);
    return ok && out->count > 0;
}

// The cleanup rules for one linked worktree, cheapest first: locked, age (read before any git command runs in it),
// in-progress operation / uncommitted changes, unpushed commits.
Verdict check_worktree(const char* git_exe, const WorktreeRepo* repo, const WorktreeEntry* e, const char* wt_norm,
                       const WorktreeCleanOpts* opts, u64 now_ms, u64* touch_out) {
    if (e->locked) return V_LOCKED;
    const u32 timeout_ms = git_timeout(opts);
    char gitdir[1024] = {};
    read_worktree_gitdir(wt_norm, gitdir, sizeof(gitdir));
    const u64 touch = worktree_last_touch_ms(wt_norm, gitdir);
    if (touch_out) *touch_out = touch;
    if (opts->min_age_ms > 0 && (touch == 0 || now_ms <= touch || now_ms - touch < opts->min_age_ms)) return V_RECENT;
    if (has_in_progress_git_op(gitdir) || !worktree_is_clean(git_exe, wt_norm, timeout_ms, opts->cancel))
        return is_cancelled(opts) ? V_CANCELLED : V_DIRTY;
    if (!worktree_has_no_unpushed_commits(git_exe, repo, e, wt_norm, timeout_ms, opts->cancel))
        return is_cancelled(opts) ? V_CANCELLED : V_UNPUSHED;
    return V_OK;
}

void count_kept(Verdict v, WorktreeCleanResult* r) {
    switch (v) {
        case V_RECENT: ++r->kept_recent; break;
        case V_DIRTY: ++r->kept_dirty; break;
        case V_UNPUSHED: ++r->kept_unpushed; break;
        case V_LOCKED: ++r->kept_locked; break;
        case V_CANCELLED: r->cancelled = true; break;
        default: break;
    }
}

const char* last_component(const char* path) {
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if ((*p == '\\' || *p == '/') && p[1]) name = p + 1;
    return name;
}
}  // namespace

void worktree_parse_list(const char* text, u32 len, Vec<WorktreeEntry>* out) {
    out->count = 0;
    if (!text || !len) return;
    WorktreeEntry cur = {};
    bool active = false;
    auto flush = [&]() {
        if (active && cur.path[0]) vec_push(out, cur);
        cur = {};
        active = false;
    };
    for (u32 i = 0; i < len;) {
        u32 e = i;
        while (e < len && text[e] != '\n') ++e;
        u32 n = e - i;
        if (n && text[i + n - 1] == '\r') --n;
        const char* line = text + i;
        if (n == 0) {
            flush();
        } else if (n > 9 && !memcmp(line, "worktree ", 9)) {
            flush();
            active = true;
            const u32 plen = n - 9 < sizeof(cur.path) - 1 ? n - 9 : (u32)sizeof(cur.path) - 1;
            memcpy(cur.path, line + 9, plen);
            cur.path[plen] = 0;
        } else if (active) {
            if (n > 5 && !memcmp(line, "HEAD ", 5)) {
                const u32 hlen = n - 5 < sizeof(cur.head) - 1 ? n - 5 : (u32)sizeof(cur.head) - 1;
                memcpy(cur.head, line + 5, hlen);
                cur.head[hlen] = 0;
            } else if (n > 7 && !memcmp(line, "branch ", 7)) {
                const u32 blen = n - 7 < sizeof(cur.branch) - 1 ? n - 7 : (u32)sizeof(cur.branch) - 1;
                memcpy(cur.branch, line + 7, blen);
                cur.branch[blen] = 0;
            } else if (n == 4 && !memcmp(line, "bare", 4)) {
                cur.bare = true;
            } else if (n == 8 && !memcmp(line, "detached", 8)) {
                cur.detached = true;
            } else if ((n == 6 && !memcmp(line, "locked", 6)) || (n > 7 && !memcmp(line, "locked ", 7))) {
                cur.locked = true;
            } else if ((n == 8 && !memcmp(line, "prunable", 8)) || (n > 9 && !memcmp(line, "prunable ", 9))) {
                cur.prunable = true;
            }
        }
        i = e + 1;
    }
    flush();
}

void worktree_clean_summary(const WorktreeCleanResult* r, char* out, u32 cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (!r) return;
    if (r->no_git) {
        str_copy(out, cap, "Couldn't clean up worktrees: git not found.");
        return;
    }
    if (r->cancelled) {
        if (r->removed) snprintf(out, cap, "Removed %u %s before cancelling.", r->removed, r->removed == 1 ? "worktree" : "worktrees");
        else str_copy(out, cap, "Worktree cleanup cancelled.");
        return;
    }
    if (r->repos_checked == 0) {
        str_copy(out, cap, "No git repositories found in your projects.");
        return;
    }
    if (r->worktrees_found == 0) {
        str_copy(out, cap, "No project worktrees found.");
        return;
    }
    if (r->removed > 0) {
        snprintf(out, cap, "Removed %u %s", r->removed, r->removed == 1 ? "worktree" : "worktrees");
        if (r->failed > 0) {
            char f[48];
            snprintf(f, sizeof(f), ", %u failed", r->failed);
            str_append(out, cap, f);
        }
        append_kept_reasons(r, out, cap);
        str_append(out, cap, ".");
        return;
    }
    if (r->failed > 0) {
        snprintf(out, cap, "Couldn't remove %u %s (files in use?)", r->failed, r->failed == 1 ? "worktree" : "worktrees");
        append_kept_reasons(r, out, cap);
        str_append(out, cap, ".");
        return;
    }
    str_copy(out, cap, "No stale worktrees to remove");
    append_kept_reasons(r, out, cap);
    str_append(out, cap, ".");
}

void worktree_scan_free(WorktreeScan* s) {
    vec_free(&s->repos);
    vec_free(&s->items);
}

void worktree_clean_scan(const WorktreeCleanOpts* opts, WorktreeScan* out, WorktreeCleanResult* res) {
    *res = {};
    out->git_exe[0] = 0;
    out->repos.count = 0;
    out->items.count = 0;
    if (!opts || !opts->roots || !opts->root_count) return;
    if (!env_find_git(opts->bin_dir, out->git_exe, sizeof(out->git_exe))) {
        res->no_git = true;
        return;
    }
    const char* git_exe = out->git_exe;
    const u32 timeout_ms = git_timeout(opts);
    const u64 now_ms = opts->now_ms ? opts->now_ms : now_utc_ms();
    Vec<PathItem> keep = {};
    build_keep(opts, &keep);

    // Pass 1: distinct repositories and their linked worktrees, so progress has an accurate total.
    Vec<WorktreeCandidate> found = {};
    Vec<WorktreeEntry> parsed = {};
    for (u32 ri = 0; ri < opts->root_count; ++ri) {
        if (is_cancelled(opts)) {
            res->cancelled = true;
            break;
        }
        const char* root = opts->roots[ri];
        if (!root || !root[0] || !path_is_dir(root)) continue;
        if (!list_worktrees(git_exe, root, timeout_ms, opts->cancel, &parsed)) continue;

        char main_norm[1024];
        if (!norm_drive_path(parsed.data[0].path, main_norm, sizeof(main_norm))) continue;
        bool seen = false;
        for (u32 i = 0; i < out->repos.count && !seen; ++i) seen = str_ieq(out->repos.data[i].main_path, main_norm);
        if (seen) continue;
        ++res->repos_checked;

        WorktreeRepo repo = {};
        str_copy(repo.main_path, sizeof(repo.main_path), main_norm);
        str_copy(repo.main_head, sizeof(repo.main_head), parsed.data[0].head);
        str_copy(repo.main_branch, sizeof(repo.main_branch), parsed.data[0].branch);
        const char* label = opts->root_labels && opts->root_labels[ri] ? opts->root_labels[ri] : "";
        str_copy(repo.label, sizeof(repo.label), label[0] ? label : last_component(main_norm));
        if (parsed.count > 1) fetch_base_refs(git_exe, &repo, timeout_ms, opts->cancel);
        const u32 repo_idx = out->repos.count;
        vec_push(&out->repos, repo);

        // Entries 1..N-1 are linked worktrees; entry 0 is always the main worktree and is never deleted.
        for (u32 wi = 1; wi < parsed.count; ++wi) {
            const WorktreeEntry& e = parsed.data[wi];
            if (e.bare || e.prunable) continue;
            char wt_norm[1024];
            if (!norm_drive_path(e.path, wt_norm, sizeof(wt_norm))) continue;
            if (str_ieq(wt_norm, main_norm)) continue;
            if (is_protected_root(wt_norm, keep)) continue;
            if (!is_real_linked_worktree_dir(wt_norm)) continue;
            WorktreeCandidate c = {};
            c.entry = e;
            c.repo = repo_idx;
            str_copy(c.path, sizeof(c.path), wt_norm);
            vec_push(&found, c);
        }
    }

    // Pass 2: age, cleanliness and unpushed commits; the eligible ones become candidates.
    res->worktrees_found = found.count;
    for (u32 i = 0; i < found.count && !res->cancelled; ++i) {
        WorktreeCandidate& c = found.data[i];
        if (is_cancelled(opts)) {
            res->cancelled = true;
            break;
        }
        if (opts->on_progress) opts->on_progress(opts->progress_user, i, found.count, c.path);
        const Verdict v = check_worktree(git_exe, &out->repos.data[c.repo], &c.entry, c.path, opts, now_ms, &c.last_touch_ms);
        if (v != V_OK) {
            count_kept(v, res);
            continue;
        }
        str_copy(c.name, sizeof(c.name), last_component(c.path));
        c.size = WORKTREE_SIZE_UNKNOWN;
        c.selected = true;
        vec_push(&out->items, c);
    }
    if (opts->on_progress) opts->on_progress(opts->progress_user, found.count, found.count, "");
    vec_free(&found);
    vec_free(&parsed);
    vec_free(&keep);
}

bool worktree_clean_remove(const WorktreeCleanOpts* opts, const WorktreeScan* scan, u32 idx, WorktreeCleanResult* res,
                           WorktreeBytesFn on_bytes, void* user) {
    if (!opts || !scan || idx >= scan->items.count || !scan->git_exe[0]) return false;
    if (is_cancelled(opts)) {
        res->cancelled = true;
        return false;
    }
    const WorktreeCandidate& c = scan->items.data[idx];
    const char* git_exe = scan->git_exe;
    const u32 timeout_ms = git_timeout(opts);
    const u64 now_ms = opts->now_ms ? opts->now_ms : now_utc_ms();

    // Fresh state: the worktree (or its repository) may have changed since the scan.
    WorktreeRepo repo = scan->repos.data[c.repo];
    Vec<WorktreeEntry> list = {};
    WorktreeEntry e = {};
    bool listed = false, found = false;
    if (list_worktrees(git_exe, repo.main_path, timeout_ms, opts->cancel, &list)) {
        listed = true;
        str_copy(repo.main_head, sizeof(repo.main_head), list.data[0].head);
        str_copy(repo.main_branch, sizeof(repo.main_branch), list.data[0].branch);
        for (u32 i = 1; i < list.count && !found; ++i) {
            char norm[1024];
            if (norm_drive_path(list.data[i].path, norm, sizeof(norm)) && str_ieq(norm, c.path)) {
                e = list.data[i];
                found = true;
            }
        }
    }
    vec_free(&list);

    bool removed = false;
    Vec<PathItem> keep = {};
    build_keep(opts, &keep);
    if (!found) {
        if (is_cancelled(opts)) res->cancelled = true;
        else if (!listed || path_is_dir(c.path)) ++res->failed;       // else already gone
    } else if (e.bare || e.prunable || is_protected_root(c.path, keep) || !is_real_linked_worktree_dir(c.path)) {
        ++res->failed;
    } else {
        const Verdict v = check_worktree(git_exe, &repo, &e, c.path, opts, now_ms, nullptr);
        if (v != V_OK) {
            count_kept(v, res);
        } else {
            u64 bytes = 0;
            const bool files_ok = worktree_delete_contents(c.path, opts->cancel, on_bytes, user, &bytes);
            res->bytes_freed += bytes;
            if (files_ok && git_remove_worktree(git_exe, repo.main_path, c.path, timeout_ms, opts->cancel)) {
                removed = true;
                ++res->removed;
                if (try_delete_merged_branch(git_exe, repo.main_path, e.branch, timeout_ms, opts->cancel)) ++res->branches_deleted;
            } else if (is_cancelled(opts)) {
                res->cancelled = true;
            } else {
                ++res->failed;
            }
        }
    }
    vec_free(&keep);
    return removed;
}

void worktree_clean_projects(const WorktreeCleanOpts* opts, WorktreeCleanResult* out) {
    WorktreeScan scan = {};
    worktree_clean_scan(opts, &scan, out);
    for (u32 i = 0; i < scan.items.count && !out->cancelled; ++i) worktree_clean_remove(opts, &scan, i, out, nullptr, nullptr);
    worktree_scan_free(&scan);
}
