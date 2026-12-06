#pragma once
// Background runner + UI status for automatic worktree cleanup (project/worktrees.h). UI thread only.
#include "zc/types.h"

// Starts cleaning stale worktrees (>= 24 h, no uncommitted changes, no unpushed commits) across all added projects.
void wt_clean_start_all();
// Starts cleaning stale worktrees for a single project (all added project roots remain protected).
void wt_clean_start_project(const char* project_id);

bool wt_clean_busy();
// Live progress while running, else the summary of the last run ("" if none yet). Returns true when non-empty.
bool wt_clean_status(char* out, u32 cap, bool* is_err = nullptr);
