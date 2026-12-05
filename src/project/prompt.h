#pragma once
// System prompt assembly (DESIGN.md §7). Pure except for reading instruction / skill files under the given roots.
//
// cached  = app preamble + static environment + worktree rule (git projects) + suggested replies rule + skills index
// rest    = global saved instructions + project saved instructions + instruction files (AGENTS.md / CLAUDE.md /
//           GEMINI.md in the main root; identical files included once), each under a short heading (cached with prefix)
// dynamic = volatile session info (date, live git status, per-chat scratch folder), sent uncached after breakpoint
#include "zc/vec.h"

struct PromptInputs {
    const char* const* roots;           // project folders (normalized); roots[0] = main root
    u32 root_count;
    const char* shell_desc;             // "Git Bash (C:/Program Files/Git/bin/bash.exe)" / "cmd.exe (Git Bash not found)"
    const char* bin_dir;                // bundled programs folder (scanned for rg / fd / jq / python) or null
    const char* global_instructions;    // "" = none
    const char* project_instructions;   // "" = none
    bool read_agents_md, read_claude_md, read_gemini_md;
    const char* preamble_override;      // null / "" = built-in preamble
    const char* model_desc;             // "Claude Opus 5.5 (anthropic)", informational
    bool use_worktrees;                 // git project: code changes go in a worktree (project/worktrees.h)
    bool is_scratch_chat;               // project-less chat: roots[0] is a per-session scratch dir (placed in dynamic)
    bool hide_browser;                  // omit browser note from built-in preamble
    bool hide_peregrine;                // omit peregrine note from built-in preamble
};

// The built-in app preamble (versioned with the app).
const char* prompt_default_preamble();
// Builds the prompt parts (NUL-terminated). When `dynamic` is non-null, volatile session info (date, live git status,
// scratch folder) goes into `dynamic` instead of `cached`. Instruction files over 256 KB are cut with a note.
bool prompt_build(const PromptInputs* in, Vec<char>* cached, Vec<char>* rest, Vec<char>* dynamic = nullptr);
// The project's saved instructions followed by its instructions file's text (`file`: absolute or relative to
// `main_root`; "" = none), as one text for PromptInputs.project_instructions. A file that can't be read leaves a
// one-line note. Network / device paths are never touched; a link at that name leading out of its folder is refused.
void prompt_project_instructions(const char* saved, const char* main_root, const char* file, Vec<char>* out);
// Note added to the next user message when instructions changed mid-session (the system prompt stays frozen):
// a header line, then the whole new `rest` (or "(no instructions)").
void prompt_instructions_changed_note(const PromptInputs* in, Vec<char>* out);
// The instructions an earlier note carries ("" for "(no instructions)"); null when `text` isn't such a note.
const char* prompt_note_rest(const char* text);
