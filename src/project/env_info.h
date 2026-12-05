#pragma once
// The prompt's environment block (DESIGN.md §7 step 2): date, Windows version, shell, model, project folders, git
// state, programs found. Runs git (2 s timeout per root), so call it off the UI thread.
#include "zc/vec.h"

struct PromptInputs;

// "Windows 11 Pro 25H2 (build 26300.1234)": RtlGetVersion + the registry's edition / display version.
void env_windows_version(char* out, u32 cap);
// Today's local date: "2026-12-04 (Friday)".
void env_date(char* out, u32 cap);
// git.exe in bin_dir / on PATH, else the Git for Windows one next to Git Bash. False when none is found.
bool env_find_git(const char* bin_dir, char* out, u32 cap);
// Git summary for a folder: "branch dev (ahead 2 of origin/dev); 3 modified, 1 untracked" or "clean". False when
// the folder isn't in a git repository, git is missing or it took longer than `timeout_ms`.
bool env_git_summary(const char* root, const char* bin_dir, u32 timeout_ms, char* out, u32 cap);
// Which of rg, fd, jq, python, git, node, uv are found in bin_dir or on PATH: "rg, fd, git (not found: jq, ...)".
void env_programs(const char* bin_dir, char* out, u32 cap);

// Static environment block ("# Environment": OS, Shell, Model, Project folders [unless scratch chat], Programs —
// no Date, live Git status, or per-chat scratch path). Stable across chats for prompt caching.
void env_info_static(const PromptInputs* in, Vec<char>* out);
// Volatile session environment ("# Session": Date, Scratch folder if is_scratch_chat, live Git summary).
void env_info_dynamic(const PromptInputs* in, Vec<char>* out);
// The whole block as markdown ("# Environment" + "- key: value" lines), appended to out.
void env_info_text(const PromptInputs* in, Vec<char>* out);
