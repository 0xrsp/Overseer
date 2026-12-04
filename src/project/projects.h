#pragma once
// Projects: folders + defaults + saved instructions, listed in projects.ini (config dir). UI-thread owned.
//
// projects.ini: one [Project] section per project: Id, Name, Root= (repeated; the first is the main root), Account,
// Model, Effort, Mode, InstructionsFile, Instructions (inline, multi-line via ini escapes), Flags, Created, LastUsed.
// The id is the FNV-1a 64 hex of the lower-cased normalized main root at creation; it names the sessions folder, so it
// stays when roots change. Rows with a bad / duplicate id or no root are dropped on load.
#include "core/vec.h"

constexpr u32 PROJECT_ROOTS_MAX = 8;
constexpr u32 PROJECT_ID_LEN = 17;              // 16 hex digits + NUL

enum ProjectFlags : u32 {
    PRJ_ADE_DIR = 1,            // use the committed .ade/ folder (instructions, rules, MCP, skills) over our settings
    PRJ_NO_AGENTS_MD = 2,       // instruction files turned off for this project (all read by default)
    PRJ_NO_CLAUDE_MD = 4,
    PRJ_NO_GEMINI_MD = 8,
    PRJ_NO_WORKTREES = 16,      // code changes in the project folder itself, not in an agent worktree
};

struct Project {
    char id[PROJECT_ID_LEN];
    char name[128];
    u32 root_count;
    char roots[PROJECT_ROOTS_MAX][512];         // normalized absolute folders
    u32 default_account;                        // 0 = global default
    char default_model[64];
    u8 default_effort;                          // EFF_DEFAULT = none
    char default_mode[32];                      // "" = global default
    char instructions_file[512];                // saved instructions from a file (absolute or relative to roots[0])
    char instructions[8192];                    // inline saved instructions
    u32 flags;                                  // ProjectFlags
    u64 created_ms, last_used_ms;
};

struct ProjectTable {
    Vec<Project> rows;
};

void projects_free(ProjectTable* t);
// Pure text <-> table (parse clears the table first).
void projects_parse(ProjectTable* t, const char* text, u64 len);
void projects_write(const ProjectTable* t, Vec<char>* out);
// projects.ini in the config dir (path8 = null) or the given file. Load: empty table when missing.
bool projects_load(ProjectTable* t, const char* path8 = nullptr);
bool projects_save(const ProjectTable* t, const char* path8 = nullptr);

// Absolute path with backslashes and no trailing separator ("C:\" stays). False when it doesn't fit / is empty.
bool project_normalize_path(const char* in, char* out, u32 cap);
// Id of a folder: FNV-1a 64 of the lower-cased normalized path, 16 lower-case hex digits.
void project_id_for_path(const char* path, char out[PROJECT_ID_LEN]);

// Adds a project for `root` (name = "" → the folder's name). Returns the existing project when one already has that
// id; null when the path is bad or out of memory. The pointer is valid until the table changes.
Project* projects_add(ProjectTable* t, const char* root, const char* name);
bool projects_remove(ProjectTable* t, const char* id);
Project* projects_find(ProjectTable* t, const char* id);
// The project whose root contains `path` (the root itself or below it); the longest root wins. Null when none.
Project* projects_find_by_path(ProjectTable* t, const char* path);
// Adds another root folder (normalized; duplicates ignored). False when full or bad.
bool project_add_root(Project* p, const char* path);
