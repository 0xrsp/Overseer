#pragma once
// Agent worktrees (DESIGN.md §7): in a git project the agent makes code changes in its own worktree under
// <project folder>/.overseer/worktrees/<name>, on a new branch cut from dev (else main, else master), never in the
// user's checkout. Also cleans stale linked worktrees across added projects (clean, no unpushed commits, >= 24 h).
#include "zc/vec.h"
#include <atomic>

constexpr u32 WORKTREE_BRANCH_CAP = 256;
constexpr u32 WORKTREE_GIT_TIMEOUT_MS = 2000;
constexpr u64 WORKTREE_CLEAN_MIN_AGE_MS = 24ULL * 60ULL * 60ULL * 1000ULL;

// Whether `root` is inside a git repository, and its base branch for new worktrees: the first local branch of dev,
// main, master that exists, else "" (the agent cuts from the current branch). Runs git (off the UI thread). False
// when not a repository, git is missing or it took longer than `timeout_ms`.
bool worktree_base_branch(const char* root, const char* bin_dir, u32 timeout_ms, char* base, u32 cap);
// The base branch from `git for-each-ref --format=%(refname:short)` output (one name per line). Pure.
void worktree_pick_base(const char* refs, u32 len, char* base, u32 cap);
// The rule as a markdown section ("# Worktrees" + bullets), appended to out. `heading` = "#" / "##".
void worktree_rule_text(const char* root, const char* base, const char* heading, Vec<char>* out);

// ---- worktree cleanup (worktrees_clean.cpp) ----------------------------------------------------------------

// One entry parsed from `git worktree list --porcelain`.
struct WorktreeEntry {
    char path[1024];            // path reported by git
    char head[64];              // commit hex ("" when bare / unborn)
    char branch[256];           // full ref e.g. "refs/heads/feat" ("" when detached / bare)
    bool bare;
    bool detached;
    bool locked;
    bool prunable;
};

// Parses `git worktree list --porcelain` output into `out` (the first entry is the main worktree). Pure.
void worktree_parse_list(const char* text, u32 len, Vec<WorktreeEntry>* out);

struct WorktreeCleanResult {
    u32 repos_checked;          // distinct git repositories scanned
    u32 worktrees_found;        // linked worktrees examined (excluding main worktree & registered project roots)
    u32 removed;                // worktrees successfully removed
    u32 branches_deleted;       // merged local branches safely deleted via `git branch -d`
    u32 kept_recent;            // skipped: touched within min_age_ms (< 24 h)
    u32 kept_dirty;             // skipped: uncommitted / untracked changes or in-progress merge / rebase
    u32 kept_unpushed;          // skipped: unpushed / unmerged commits (or unreadable commit state)
    u32 kept_locked;            // skipped: locked worktree
    u32 failed;                 // eligible worktrees whose removal failed (e.g. files in use)
    u64 bytes_freed;            // file bytes deleted from removed worktrees
    bool no_git;                // true if git.exe couldn't be found
    bool cancelled;             // true if stopped early via cancel
};

// Concise human-readable summary for toasts and Settings. Pure.
void worktree_clean_summary(const WorktreeCleanResult* r, char* out, u32 cap);

typedef void (*WorktreeCleanProgressFn)(void* user, u32 done, u32 total, const char* path);

struct WorktreeCleanOpts {
    const char* const* roots;       // project root folders to scan
    const char* const* root_labels; // optional, parallel to roots: group label (project name) for its repository
    u32 root_count;
    const char* const* keep_roots;  // all added project roots (never delete a worktree matching or containing one)
    u32 keep_root_count;
    const char* bin_dir;            // optional bundled bin dir
    u64 min_age_ms;                 // minimum age since last touch (WORKTREE_CLEAN_MIN_AGE_MS = 24 h; 0 = any age)
    u64 now_ms;                     // current Unix epoch ms (0 = real UTC wall clock)
    u32 timeout_ms;                 // per-command timeout (0 = default 15000 ms)
    std::atomic<bool>* cancel;      // optional stop flag
    WorktreeCleanProgressFn on_progress;
    void* progress_user;
};

// A repository found by worktree_clean_scan (deduplicated by its main worktree).
struct WorktreeRepo {
    char main_path[1024];       // normalized main worktree path
    char main_head[64];
    char main_branch[256];
    char base_names[3][32];     // "refs/heads/dev" / main / master that exist
    char base_oids[3][64];
    u32 base_count;
    char label[128];            // root_labels entry of the root it was found from, else the main folder's name
};

constexpr u64 WORKTREE_SIZE_UNKNOWN = ~0ull;

// A linked worktree that passed every cleanup check at scan time.
struct WorktreeCandidate {
    WorktreeEntry entry;        // as listed by git at scan time
    char path[1024];            // normalized path
    char name[128];             // folder name
    u32 repo;                   // index into WorktreeScan::repos
    u64 last_touch_ms;
    u64 size;                   // file bytes, WORKTREE_SIZE_UNKNOWN until measured (caller's worktree_dir_size)
    bool selected;              // caller's choice (scan sets true)
};

struct WorktreeScan {
    char git_exe[1024];
    Vec<WorktreeRepo> repos;
    Vec<WorktreeCandidate> items; // grouped by repository, in git's order
};
void worktree_scan_free(WorktreeScan* s);

// Finds the linked worktrees under `opts->roots` that have no uncommitted changes, no unpushed commits (every commit
// on HEAD is on a remote or already an ancestor of the main checkout / base branch) and are older than
// `opts->min_age_ms`. Fills the kept_* / repos_checked / worktrees_found counts of `res`; removes nothing.
// Runs git synchronously — call off the UI thread.
void worktree_clean_scan(const WorktreeCleanOpts* opts, WorktreeScan* out, WorktreeCleanResult* res);

typedef void (*WorktreeBytesFn)(void* user, u64 bytes_done);

// Re-checks scan item `idx` against the same rules (its state may have changed since the scan) and removes it: deletes
// its files (reporting the bytes deleted so far), then `git worktree remove --force` (never a locked one) and
// best-effort `git branch -d` of its merged branch. Updates `res` (removed / kept_* / failed / bytes_freed /
// cancelled). True when removed.
bool worktree_clean_remove(const WorktreeCleanOpts* opts, const WorktreeScan* scan, u32 idx, WorktreeCleanResult* res,
                           WorktreeBytesFn on_bytes, void* user);

// worktree_clean_scan + worktree_clean_remove of every candidate. Synchronous — call off the UI thread.
void worktree_clean_projects(const WorktreeCleanOpts* opts, WorktreeCleanResult* out);

// ---- worktree files (worktrees_files.cpp) ------------------------------------------------------------------

// Total file bytes under `dir` (never follows reparse points; bounded depth). Stops early (partial sum, *complete =
// false) when `cancel` is set.
u64 worktree_dir_size(const char* dir, std::atomic<bool>* cancel, bool* complete = nullptr);
// Deletes everything under `dir` except its top-level `.git` file, deepest first: read-only files are made writable;
// reparse points (junctions, symlinks) are removed themselves, never followed. Stops at the first failure or when
// `cancel` is set. `on_bytes` gets the running total of deleted file bytes. True when only `.git` is left.
bool worktree_delete_contents(const char* dir, std::atomic<bool>* cancel, WorktreeBytesFn on_bytes, void* user,
                              u64* bytes_deleted);
