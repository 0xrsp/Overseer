// Config load / atomic save and instructions.md (config.h).
#include "config/config.h"
#include "config/file_io.h"
#include "project/paths.h"
#include <stdlib.h>

namespace {
constexpr u64 CONFIG_FILE_MAX = 4 * MiB;            // a real config is a few KiB; anything bigger is not ours
constexpr u64 INSTRUCTIONS_MAX = 4 * MiB;
}  // namespace

bool config_load(Config* c) {
    config_defaults(c);
    const char* path = paths_ini_file();
    if (paths_ini_none() || !path[0]) return false;
    u32 len = 0;
    char* text = file_read_all(path, CONFIG_FILE_MAX, &len);
    if (!text) return false;
    config_parse(c, text, len);
    free(text);
    return true;
}

bool config_save(const Config* c) {
    const char* path = paths_ini_file();
    if (paths_ini_none() || !path[0]) return false;
    Vec<char> text = {};
    config_write(c, &text);
    const bool ok = text.count && file_write_atomic(path, text.data, text.count);
    vec_free(&text);
    return ok;
}

static bool instructions_path(char* out, u32 cap) {
    if (paths_ini_none() || !paths_ini_file()[0]) return false;
    char dir[PATH_CAP];
    path_dir_of(dir, sizeof(dir), paths_ini_file());
    return dir[0] && path_join(out, cap, dir, "instructions.md");
}

char* config_instructions_load(u32* len) {
    if (len) *len = 0;
    char path[PATH_CAP];
    char* text = instructions_path(path, sizeof(path)) ? file_read_all(path, INSTRUCTIONS_MAX, len) : nullptr;
    if (!text) text = (char*)calloc(1, 1);
    return text;
}

bool config_instructions_save(const char* text, u32 len) {
    char path[PATH_CAP];
    return instructions_path(path, sizeof(path)) && file_write_atomic(path, text, len);
}
