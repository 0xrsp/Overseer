#pragma once
// Chats: conversations that aren't tied to a project folder. They belong to the reserved pseudo-project "chats",
// which is never stored in projects.ini (ProjectTable never holds it: the GUI handles it explicitly). Their sessions
// live in <data dir>\sessions\chats\ like any project's; each chat works in its own private scratch folder
// <data dir>\chats\<session id>\ (created on the first send), used as the tool root. No instruction files are read
// for chats; the project-instructions slot carries one line saying where the agent is.
#include "core/types.h"

struct TurnContext;

constexpr const char* CHATS_ID = "chats";
constexpr const char* CHATS_NAME = "Chats";

bool chats_is(const char* project_id);

// ---- pure ----
// <chats_dir>\<session id>. False (out = "") when the id isn't a safe file name (path_id_ok) or it doesn't fit.
bool chats_scratch_path(const char* chats_dir, const char* session_id, char* out, u32 cap);
// The delete guard: true only when `path` is exactly one valid id-named folder directly below `chats_dir` (ASCII
// case-insensitive prefix, backslashes) and `chats_dir` is an absolute folder named "chats".
bool chats_scratch_path_ok(const char* chats_dir, const char* path);
// The project-instructions line for a chat working in `folder`.
void chats_instructions(const char* folder, char* out, u32 cap);
// Makes `ctx` a chat's context: root = folder, no extra roots, project instructions = the line above (written to
// instr / instr_cap, which must outlive ctx's use), no instruction files.
void chats_turn_context(TurnContext* ctx, const char* folder, char* instr, u32 instr_cap);

// ---- files (data dir from project/paths.h) ----
// The scratch folder of a chat; created (with its parents) when `create`. False when the id is bad / doesn't fit /
// creating failed.
bool chats_scratch_dir(const char* session_id, bool create, char* out, u32 cap);
// Deletes <data dir>\chats\<session id> and everything in it, nothing else: the path is rebuilt from the id and
// checked with chats_scratch_path_ok; reparse points (junctions, symlinks) are removed, never followed. True when
// the folder is gone afterwards (also when it never existed).
bool chats_scratch_delete(const char* session_id);
