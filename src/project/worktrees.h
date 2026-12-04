#pragma once
// Agent worktrees (DESIGN.md §7): in a git project the agent makes code changes in its own worktree under
// <project folder>/.overseer/worktrees/<name>, on a new branch cut from dev (else main, else master), never in the
// user's checkout. The app only tells the agent (prompt rule); the agent runs the git commands with its shell.
#include "core/vec.h"

constexpr u32 WORKTREE_BRANCH_CAP = 256;
constexpr u32 WORKTREE_GIT_TIMEOUT_MS = 2000;

// Whether `root` is inside a git repository, and its base branch for new worktrees: the first local branch of dev,
// main, master that exists, else "" (the agent cuts from the current branch). Runs git (off the UI thread). False
// when not a repository, git is missing or it took longer than `timeout_ms`.
bool worktree_base_branch(const char* root, const char* bin_dir, u32 timeout_ms, char* base, u32 cap);
// The base branch from `git for-each-ref --format=%(refname:short)` output (one name per line). Pure.
void worktree_pick_base(const char* refs, u32 len, char* base, u32 cap);
// The rule as a markdown section ("# Worktrees" + bullets), appended to out. `heading` = "#" / "##".
void worktree_rule_text(const char* root, const char* base, const char* heading, Vec<char>* out);
