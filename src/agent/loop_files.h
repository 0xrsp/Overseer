#pragma once
// Session files outside the JSONL (session_files.cpp). Separate from loop_internal.h because project/paths.h
// (config/file_io.h) and agent/glob.h both define PATH_CAP, so no translation unit can include both.
#include "core/vec.h"

bool loop_checkpoints_dir(const char* session_id, char* out, u32 cap);
// The system prompt frozen at the session's first send, kept beside its checkpoints ("prompt.txt":
// cached part, NUL, rest) so a reopened session sends the same prompt. Both Vecs get text (count = length,
// NUL-terminated, as buf_append leaves it).
bool loop_prompt_save(const char* session_id, const char* cached, const char* rest);
bool loop_prompt_load(const char* session_id, Vec<char>* cached, Vec<char>* rest);
