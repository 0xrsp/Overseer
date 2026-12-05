// Project table and projects.ini (projects.h).
#include "project/projects.h"
#include "config/file_io.h"
#include "config/ini.h"
#include "zc/str.h"
#include "llm/ids.h"
#include "llm/transcript.h"
#include "project/paths.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u64 PROJECTS_FILE_MAX = 16 * MiB;
constexpr u32 PROJECTS_MAX = 2048;
constexpr u32 WPATH = 1024;
}  // namespace

void projects_free(ProjectTable* t) { vec_free(&t->rows); }

Project* projects_find(ProjectTable* t, const char* id) {
    for (u32 i = 0; id && i < t->rows.count; ++i)
        if (!strcmp(t->rows.data[i].id, id)) return &t->rows.data[i];
    return nullptr;
}

bool project_normalize_path(const char* in, char* out, u32 cap) {
    if (cap) out[0] = 0;
    wchar_t win[WPATH], wout[WPATH];
    if (!in || !in[0] || !wide_from_utf8_trunc(win, WPATH, in)) return false;
    for (wchar_t* p = win; *p; ++p)
        if (*p == L'/') *p = L'\\';
    const DWORD n = GetFullPathNameW(win, WPATH, wout, nullptr);
    if (n == 0 || n >= WPATH) return false;
    u32 len = n;
    while (len > 3 && wout[len - 1] == L'\\') wout[--len] = 0;
    if (len == 2 && wout[1] == L':') wout[len++] = L'\\', wout[len] = 0;      // "C:" → "C:\"
    if (len >= 2 && wout[1] == L':' && wout[0] >= L'a' && wout[0] <= L'z') wout[0] = (wchar_t)(wout[0] - 32);
    return utf8_from_wide_trunc(out, cap, wout) > 0 && strlen(out) + 1 < cap;
}

// Lower-cased UTF-16 of a UTF-8 path (Unicode-aware, like the file system's case folding for common scripts).
static u32 lower_wide(const char* path, wchar_t* out, u32 cap) {
    const u32 n = wide_from_utf8_trunc(out, cap, path);
    if (n) CharLowerBuffW(out, n);
    return n;
}

void project_id_for_path(const char* path, char out[PROJECT_ID_LEN]) {
    wchar_t w[WPATH];
    char lower[WPATH * 3];
    const u32 n = lower_wide(path, w, WPATH);
    const u32 len = n ? utf8_from_wide_trunc(lower, sizeof(lower), w) : 0;
    snprintf(out, PROJECT_ID_LEN, "%016llx", (unsigned long long)hash_fnv1a64(lower, len));
}

static bool same_path(const char* a, const char* b) {
    wchar_t wa[WPATH], wb[WPATH];
    return lower_wide(a, wa, WPATH) && lower_wide(b, wb, WPATH) && !wcscmp(wa, wb);
}

bool project_add_root(Project* p, const char* path) {
    char norm[512];
    if (p->root_count >= PROJECT_ROOTS_MAX || !project_normalize_path(path, norm, sizeof(norm))) return false;
    for (u32 i = 0; i < p->root_count; ++i)
        if (same_path(p->roots[i], norm)) return true;
    str_copy(p->roots[p->root_count++], sizeof(p->roots[0]), norm);
    return true;
}

Project* projects_add(ProjectTable* t, const char* root, const char* name) {
    char norm[512];
    if (!project_normalize_path(root, norm, sizeof(norm))) return nullptr;
    char id[PROJECT_ID_LEN];
    project_id_for_path(norm, id);
    if (Project* existing = projects_find(t, id)) return existing;
    if (t->rows.count >= PROJECTS_MAX) return nullptr;
    Project* p = vec_push(&t->rows);
    if (!p) return nullptr;
    memcpy(p->id, id, sizeof(id));
    str_copy(p->roots[0], sizeof(p->roots[0]), norm);
    p->root_count = 1;
    p->default_effort = EFF_DEFAULT;
    p->created_ms = tr_now_ms();
    if (name && name[0]) {
        str_copy(p->name, sizeof(p->name), name);
    } else {
        const char* base = strrchr(norm, '\\');
        str_copy(p->name, sizeof(p->name), base && base[1] ? base + 1 : norm);
    }
    return p;
}

bool projects_remove(ProjectTable* t, const char* id) {
    Project* p = projects_find(t, id);
    if (!p) return false;
    const u32 i = (u32)(p - t->rows.data);
    memmove(p, p + 1, (size_t)(t->rows.count - i - 1) * sizeof(Project));
    --t->rows.count;
    return true;
}

// True when `path` is `root` or below it (both lower-cased wide).
static bool under_root(const wchar_t* root, u32 rn, const wchar_t* path, u32 pn) {
    if (pn < rn || wcsncmp(root, path, rn)) return false;
    return pn == rn || root[rn - 1] == L'\\' || path[rn] == L'\\';
}

Project* projects_find_by_path(ProjectTable* t, const char* path) {
    char norm[WPATH];
    wchar_t wp[WPATH], wr[WPATH];
    if (!project_normalize_path(path, norm, sizeof(norm))) return nullptr;
    const u32 pn = lower_wide(norm, wp, WPATH);
    Project* best = nullptr;
    u32 best_len = 0;
    for (u32 i = 0; pn && i < t->rows.count; ++i) {
        Project* p = &t->rows.data[i];
        for (u32 r = 0; r < p->root_count; ++r) {
            const u32 rn = lower_wide(p->roots[r], wr, WPATH);
            if (rn && rn > best_len && under_root(wr, rn, wp, pn)) {
                best = p;
                best_len = rn;
            }
        }
    }
    return best;
}

void projects_parse(ProjectTable* t, const char* text, u64 len) {
    t->rows.count = 0;
    IniDoc d = {};
    if (!ini_parse(&d, text, len)) {
        ini_free(&d);
        return;
    }
    for (u32 s = ini_section(&d, "Project"); s != INI_NONE && t->rows.count < PROJECTS_MAX; s = ini_section(&d, "Project", s)) {
        Project* p = vec_push(&t->rows);
        if (!p) break;
        for (u32 e = ini_next(&d, s, "Root"); e != INI_NONE && p->root_count < PROJECT_ROOTS_MAX; e = ini_next(&d, s, "Root", e))
            if (ini_value(&d, e)[0] && strlen(ini_value(&d, e)) < sizeof(p->roots[0]))
                str_copy(p->roots[p->root_count++], sizeof(p->roots[0]), ini_value(&d, e));
        ini_get_str(&d, s, "Id", p->id, sizeof(p->id));
        if (!p->id[0] && p->root_count) project_id_for_path(p->roots[0], p->id);
        if (!p->root_count || !path_id_ok(p->id) || projects_find(t, p->id) != p) {
            --t->rows.count;
            continue;
        }
        ini_get_str(&d, s, "Name", p->name, sizeof(p->name));
        p->default_account = (u32)ini_get_i64(&d, s, "Account", 0, 0, 0xFFFFFFFFll);
        ini_get_str(&d, s, "Model", p->default_model, sizeof(p->default_model));
        p->default_effort = effort_from_id(ini_get(&d, s, "Effort"));
        ini_get_str(&d, s, "Mode", p->default_mode, sizeof(p->default_mode));
        ini_get_str(&d, s, "InstructionsFile", p->instructions_file, sizeof(p->instructions_file));
        ini_get_str(&d, s, "Instructions", p->instructions, sizeof(p->instructions));
        p->flags = (u32)ini_get_u64(&d, s, "Flags", 0);
        p->created_ms = ini_get_u64(&d, s, "Created", 0);
        p->last_used_ms = ini_get_u64(&d, s, "LastUsed", 0);
    }
    ini_free(&d);
}

void projects_write(const ProjectTable* t, Vec<char>* out) {
    for (u32 i = 0; i < t->rows.count; ++i) {
        const Project* p = &t->rows.data[i];
        ini_put_section(out, "Project");
        ini_put(out, "Id", p->id);
        ini_put(out, "Name", p->name);
        for (u32 r = 0; r < p->root_count && r < PROJECT_ROOTS_MAX; ++r) ini_put(out, "Root", p->roots[r]);
        if (p->default_account) ini_put_u64(out, "Account", p->default_account);
        if (p->default_model[0]) ini_put(out, "Model", p->default_model);
        if (p->default_effort != EFF_DEFAULT) ini_put(out, "Effort", effort_id(p->default_effort));
        if (p->default_mode[0]) ini_put(out, "Mode", p->default_mode);
        if (p->instructions_file[0]) ini_put(out, "InstructionsFile", p->instructions_file);
        if (p->instructions[0]) ini_put(out, "Instructions", p->instructions);
        ini_put_u64(out, "Flags", p->flags);
        ini_put_u64(out, "Created", p->created_ms);
        ini_put_u64(out, "LastUsed", p->last_used_ms);
    }
}

static bool projects_path(const char* path8, char* out, u32 cap) {
    if (path8 && path8[0]) return str_copy(out, cap, path8) > 0;
    return paths_config_file("projects.ini", out, cap);
}

bool projects_load(ProjectTable* t, const char* path8) {
    t->rows.count = 0;
    char path[PATH_CAP];
    if (!projects_path(path8, path, sizeof(path))) return false;
    u32 len = 0;
    char* text = file_read_all(path, PROJECTS_FILE_MAX, &len);
    if (!text) return false;
    projects_parse(t, text, len);
    free(text);
    return true;
}

bool projects_save(const ProjectTable* t, const char* path8) {
    char path[PATH_CAP];
    if (!projects_path(path8, path, sizeof(path))) return false;
    Vec<char> text = {};
    projects_write(t, &text);
    const bool ok = file_write_atomic(path, text.data ? text.data : "", text.count);
    vec_free(&text);
    return ok;
}
