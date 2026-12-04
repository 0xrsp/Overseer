// Session files outside the JSONL: checkpoints folder and the frozen system prompt (loop_files.h).
#include "agent/loop_files.h"
#include "core/json.h"
#include "project/paths.h"
#include <stdlib.h>
#include <string.h>

static constexpr u64 PROMPT_FILE_MAX = 8 * MiB;

bool loop_checkpoints_dir(const char* session_id, char* out, u32 cap) { return paths_checkpoints_dir(session_id, out, cap); }

static bool prompt_path(const char* session_id, char* out, u32 cap) {
    char dir[PATH_CAP];
    return paths_checkpoints_dir(session_id, dir, sizeof(dir)) && path_join(out, cap, dir, "prompt.txt");
}

bool loop_prompt_save(const char* session_id, const char* cached, const char* rest) {
    char path[PATH_CAP];
    if (!prompt_path(session_id, path, sizeof(path))) return false;
    Vec<char> data = {};
    buf_append(&data, cached, (u32)strlen(cached) + 1);
    buf_append(&data, rest, (u32)strlen(rest) + 1);
    const bool ok = data.count && file_write_atomic(path, data.data, data.count);
    vec_free(&data);
    return ok;
}

bool loop_prompt_load(const char* session_id, Vec<char>* cached, Vec<char>* rest) {
    char path[PATH_CAP];
    if (!prompt_path(session_id, path, sizeof(path))) return false;
    u32 len = 0;
    char* text = file_read_all(path, PROMPT_FILE_MAX, &len);
    if (!text) return false;
    const u32 a = (u32)strnlen(text, len);
    const bool ok = a < len;
    if (ok) {
        const u32 b = (u32)strnlen(text + a + 1, len - a - 1);
        cached->count = rest->count = 0;
        buf_append(cached, text, a);
        buf_append(rest, text + a + 1, b);
    }
    free(text);
    return ok;
}
