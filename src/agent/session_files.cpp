// Session files outside the JSONL: checkpoints folder, the frozen system prompt, pre-compaction archives
// (loop_files.h).
#include "agent/loop_files.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/paths.h"
#include "project/session_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static constexpr u64 PROMPT_FILE_MAX = 8 * MiB;

bool loop_checkpoints_dir(const char* session_id, char* out, u32 cap) { return paths_checkpoints_dir(session_id, out, cap); }

static bool prompt_path(const char* session_id, char* out, u32 cap) {
    char dir[PATH_CAP];
    return paths_checkpoints_dir(session_id, dir, sizeof(dir)) && path_join(out, cap, dir, "prompt.txt");
}

bool loop_prompt_save(const char* session_id, const char* cached, const char* rest, const char* dynamic) {
    char path[PATH_CAP];
    if (!prompt_path(session_id, path, sizeof(path))) return false;
    const char* c = cached ? cached : "";
    const char* r = rest ? rest : "";
    Vec<char> data = {};
    buf_append(&data, c, (u32)strlen(c) + 1);
    buf_append(&data, r, (u32)strlen(r) + 1);
    if (dynamic && dynamic[0]) buf_append(&data, dynamic, (u32)strlen(dynamic) + 1);
    const bool ok = data.count && file_write_atomic(path, data.data, data.count);
    vec_free(&data);
    return ok;
}

bool loop_session_move(const char* from, const char* to, const char* session_id) {
    if (!session_move(from, to, session_id)) return false;
    char dir[PATH_CAP], path[PATH_CAP];
    if (paths_checkpoints_dir(session_id, dir, sizeof(dir))) {
        if (path_join(path, sizeof(path), dir, "prompt.txt")) file_delete(path);
        if (path_join(path, sizeof(path), dir, "harness.txt")) file_delete(path);
    }
    return true;
}

bool loop_prompt_load(const char* session_id, Vec<char>* cached, Vec<char>* rest, Vec<char>* dynamic) {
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
        if (dynamic) {
            dynamic->count = 0;
            if (a + 1 + b < len) {
                const u32 off = a + 1 + b + 1;
                if (off < len) {
                    const u32 c = (u32)strnlen(text + off, len - off);
                    buf_append(dynamic, text + off, c);
                } else {
                    buf_append(dynamic, "", 0);
                }
            } else {
                buf_append(dynamic, "", 0);
            }
        }
    }
    free(text);
    return ok;
}

bool loop_archive_path(const char* session_id, const char* name, char* out, u32 cap) {
    char dir[PATH_CAP];
    return path_id_ok(name) && paths_checkpoints_dir(session_id, dir, sizeof(dir)) && path_join(out, cap, dir, name);
}

bool loop_archive_session(const char* project_id, const char* session_id, char* name, u32 cap) {
    char src[PATH_CAP], dst[PATH_CAP], file[48];
    if (cap) name[0] = 0;
    if (!session_path(project_id, session_id, src, sizeof(src))) return false;
    u32 n = 1;
    for (; n < 10000; ++n) {
        snprintf(file, sizeof(file), "pre-compact-%u.jsonl", n);
        if (!loop_archive_path(session_id, file, dst, sizeof(dst))) return false;
        if (!path_is_file(dst)) break;
    }
    if (n == 10000) return false;
    u32 len = 0;
    char* text = file_read_all(src, SESSION_FILE_MAX, &len);
    if (!text) return false;
    const bool ok = file_write_atomic(dst, text, len);
    free(text);
    if (ok) str_copy(name, cap, file);
    return ok;
}
