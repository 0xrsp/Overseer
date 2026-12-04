---
name: git-workflow
description: Safe, reviewable git use - inspect status and diffs before committing, small focused commits, clear messages, branches, never rewriting shared history, and following the project's own rules (commit message style, co-author policy, protected branches). Use whenever you commit, branch, merge, rebase or push.
---

# Git workflow

Git operations are shell side effects: the app's rewind does not undo them. Be deliberate.

## Before you change history

- Commit, push, merge or rebase only when the user asked for it or the project instructions say so.
- Read the project's rules first (AGENTS.md / CLAUDE.md / CONTRIBUTING.md and the instructions in your prompt): branch
  to work on, message format, whether to add co-author trailers or "generated with" lines (many projects forbid
  them; never add them unless the project asks), required checks before committing.
- `git status` and `git branch --show-current`: know where you are. Don't commit to `main` / `master` or a release
  branch unless told to.

## Committing

1. `git status --short` and `git diff` (plus `git diff --staged`): review every change you are about to commit.
2. Stage explicitly: `git add path/one path/two`. Avoid `git add -A` / `git add .` unless you checked that nothing
   unrelated (build output, scratch files, secrets, `.env`, large binaries) is in the tree.
3. One logical change per commit. Unrelated fixes go in their own commit.
4. Message: the project's style if it has one (`git log --oneline -15` shows it), else a short imperative subject
   (≤ 72 chars) and a body only when the why isn't obvious.
5. Run the project's tests / build before committing finished work when it has them.
6. Never commit secrets. If one was committed, stop and tell the user (it must be rotated; removing it from history is
   the user's call).

## Branches and history

- Never rewrite history others may have: no `git push --force`, `git rebase` or `git commit --amend` on pushed / shared
  branches. On your own unpushed commits it is fine.
- If force is really needed on your own branch, use `git push --force-with-lease`.
- Destructive commands (`git reset --hard`, `git checkout -- .`, `git clean -fd`, `git stash drop`, `git branch -D`)
  lose work: check `git status` / `git stash list` first and ask the user when anything uncommitted is not yours.
- Merge conflicts: resolve file by file, keep both sides' intent, remove every marker (`rg -n '^(<<<<<<<|>>>>>>>|=======)'`),
  build / test, then continue the merge or rebase.
- Worktrees (`git worktree list`): another agent or the user may be working there; touch only your own.

## Useful read-only commands

- `git log --oneline --graph -20`, `git show <sha> --stat`, `git diff main...HEAD --stat`
- `git blame -L 40,60 path`, `git log -S 'text' --oneline` (when a line appeared)
- `git stash list`, `git remote -v`, `git status -sb` (ahead / behind)

Set `GIT_PAGER=cat` (already set in the shell tool) and never start interactive commands (`git rebase -i`,
`git add -p`, editors without `-m`): they hang.
