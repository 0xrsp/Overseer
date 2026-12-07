#pragma once
// Worktree cleanup window (project/worktrees.h): scans for stale worktrees (>= 24 h, no uncommitted changes, no
// unpushed commits), lets the user pick which to delete, then deletes them with progress. UI thread only.
#include "zc/types.h"

// Opens the window and scans all added projects.
void wt_clean_start_all();
// Opens the window for a single project (all added project roots remain protected).
void wt_clean_start_project(const char* project_id);

// The window is open or its worker still running.
bool wt_clean_busy();
// What the window is doing, else the summary of the last cleanup ("" if none yet). Returns true when non-empty.
bool wt_clean_status(char* out, u32 cap, bool* is_err = nullptr);
