#pragma once
// Session files outside the JSONL (session_files.cpp). Separate from loop_internal.h because project/paths.h
// (config/file_io.h) and agent/glob.h both define PATH_CAP, so no translation unit can include both.
#include "zc/vec.h"

bool loop_checkpoints_dir(const char* session_id, char* out, u32 cap);
// The system prompt frozen at the session's first send, kept beside its checkpoints ("prompt.txt":
// cached part, NUL, rest, NUL [, dynamic, NUL]) so a reopened session sends the same prompt. Each Vec gets text
// (count = length, NUL-terminated, as buf_append leaves it). Older 2-string files load with an empty `dynamic`.
bool loop_prompt_save(const char* session_id, const char* cached, const char* rest, const char* dynamic = nullptr);
bool loop_prompt_load(const char* session_id, Vec<char>* cached, Vec<char>* rest, Vec<char>* dynamic = nullptr);
// Moves a closed session's file to another project (session_move) and deletes what was tied to its old folder: the
// frozen prompt (it names the folders) and the harness's ACP session id ("harness.txt", harness_store.cpp: the
// agent's own session belongs to the old working folder; the next turn starts a new one with a recap).
bool loop_session_move(const char* from, const char* to, const char* session_id);
// Before a compaction rewrites the session file: copies it to "pre-compact-<n>.jsonl" (first free n) in the
// session's checkpoints folder, so the full history stays on disk. `name` gets the file name. False on failure.
bool loop_archive_session(const char* project_id, const char* session_id, char* name, u32 cap);
// Full path of an archive named by loop_archive_session (for viewers / tests).
bool loop_archive_path(const char* session_id, const char* name, char* out, u32 cap);
