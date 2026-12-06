// Skill discovery on disk (skills.h): source folders in precedence order, one level of skill folders each.
#include "zc/str.h"
#include "project/paths.h"
#include "project/skills.h"
#include <windows.h>
#include <string.h>

namespace {
constexpr u32 SCAN_ENTRIES_MAX = 2000;      // directory entries looked at per skills folder

struct SourceOverride {
    bool set;
    bool has[3];
    char dir[3][SKILL_PATH_CAP];
};
SourceOverride s_override;
SRWLOCK s_override_lock = SRWLOCK_INIT;
}  // namespace

void skills_set_sources(const SkillSources* src) {
    AcquireSRWLockExclusive(&s_override_lock);
    s_override = {};
    if (src) {
        s_override.set = true;
        const char* v[3] = { src->bundled_dir, src->user_dir, src->home_dir };
        for (u32 i = 0; i < 3; ++i) {
            s_override.has[i] = v[i] != nullptr;
            if (v[i]) str_copy(s_override.dir[i], SKILL_PATH_CAP, v[i]);
        }
    }
    ReleaseSRWLockExclusive(&s_override_lock);
}

// Source i (0 bundled, 1 user, 2 home): the override when set, else the default. "" = none.
static void source_dir(u32 i, char* out, u32 cap) {
    out[0] = 0;
    AcquireSRWLockShared(&s_override_lock);
    const bool over = s_override.set && s_override.has[i];
    if (over) str_copy(out, cap, s_override.dir[i]);
    ReleaseSRWLockShared(&s_override_lock);
    if (over) return;
    if (i == 0) {
        wchar_t w[SKILL_PATH_CAP];
        const DWORD n = GetModuleFileNameW(nullptr, w, SKILL_PATH_CAP);
        char exe[SKILL_PATH_CAP], dir[SKILL_PATH_CAP];
        if (n == 0 || n >= SKILL_PATH_CAP || !utf8_from_wide_trunc(exe, sizeof(exe), w)) return;
        path_dir_of(dir, sizeof(dir), exe);
        path_join(out, cap, dir, "skills");
    } else if (i == 1) {
        path_join(out, cap, paths_config_dir(), "skills");
    } else {
        wchar_t w[SKILL_PATH_CAP];
        const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", w, SKILL_PATH_CAP);
        if (n > 0 && n < SKILL_PATH_CAP) utf8_from_wide_trunc(out, cap, w);
    }
}

static void list_put(SkillList* list, const Skill* s) {
    Vec<Skill>* v = &list->items;
    for (u32 i = 0; i < v->count; ++i) {
        if (str_ieq(v->data[i].name, s->name)) {
            v->data[i] = *s;
            return;
        }
    }
    if (v->count >= SKILL_MAX) return;
    u32 at = v->count;
    while (at > 0 && _stricmp(v->data[at - 1].name, s->name) > 0) --at;
    if (!vec_push(v)) return;
    memmove(v->data + at + 1, v->data + at, (size_t)(v->count - 1 - at) * sizeof(Skill));
    v->data[at] = *s;
}

void skills_scan_dir(SkillList* list, const char* dir, u8 scope) {
    if (!dir || !dir[0]) return;
    char pattern[SKILL_PATH_CAP];
    wchar_t wpat[SKILL_PATH_CAP];
    if (!path_join(pattern, sizeof(pattern), dir, "*") || !wide_from_utf8_trunc(wpat, SKILL_PATH_CAP, pattern)) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(wpat, FindExInfoBasic, &fd, FindExSearchLimitToDirectories, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    Skill* s = (Skill*)malloc(sizeof(Skill));
    char* head = (char*)malloc(SKILL_FRONTMATTER_MAX + 64);
    u32 seen = 0;
    do {
        if (!s || !head || ++seen > SCAN_ENTRIES_MAX) break;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        char name[SKILL_NAME_CAP * 4], folder[SKILL_PATH_CAP], file[SKILL_PATH_CAP];
        if (!utf8_from_wide_trunc(name, sizeof(name), fd.cFileName) || !path_join(folder, sizeof(folder), dir, name) ||
            !path_join(file, sizeof(file), folder, "SKILL.md"))
            continue;
        const u32 n = file_read_head(file, head, SKILL_FRONTMATTER_MAX + 64);
        if (n == ~0u) continue;
        SkillMeta m;
        if (!skill_parse_frontmatter(head, n, &m)) continue;
        *s = {};
        str_copy(s->name, sizeof(s->name), m.name[0] ? m.name : name);
        str_copy(s->description, sizeof(s->description), m.description);
        str_copy(s->dir, sizeof(s->dir), folder);
        s->scope = scope;
        if (!skill_name_ok(s->name) || !s->description[0]) continue;
        list_put(list, s);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    free(head);
    free(s);
}

void skills_scan(const char* const* roots, u32 root_count, SkillList* out) {
    out->items.count = 0;
    char base[SKILL_PATH_CAP], dir[SKILL_PATH_CAP];
    source_dir(0, base, sizeof(base));
    skills_scan_dir(out, base, SKILL_BUNDLED);
    source_dir(2, base, sizeof(base));
    if (base[0]) {
        if (path_join(dir, sizeof(dir), base, ".agents\\skills")) skills_scan_dir(out, dir, SKILL_USER);
        if (path_join(dir, sizeof(dir), base, ".claude\\skills")) skills_scan_dir(out, dir, SKILL_USER);
    }
    source_dir(1, base, sizeof(base));
    skills_scan_dir(out, base, SKILL_USER);
    static const char* const PROJECT_DIRS[] = { ".agents\\skills", ".claude\\skills", ".ade\\skills" };
    for (u32 k = 0; k < root_count; ++k) {
        const char* root = roots[(k + 1) % root_count];     // extra roots first, the main root last
        if (!root || !root[0]) continue;
        for (const char* sub : PROJECT_DIRS)
            if (path_join(dir, sizeof(dir), root, sub)) skills_scan_dir(out, dir, SKILL_PROJECT);
    }
}

void skills_scan_ade(const char* const* roots, u32 root_count, SkillList* out) {
    out->items.count = 0;
    char base[SKILL_PATH_CAP], dir[SKILL_PATH_CAP];
    source_dir(0, base, sizeof(base));
    skills_scan_dir(out, base, SKILL_BUNDLED);
    source_dir(1, base, sizeof(base));
    skills_scan_dir(out, base, SKILL_USER);
    for (u32 k = 0; k < root_count; ++k) {
        const char* root = roots[(k + 1) % root_count];     // extra roots first, the main root last
        if (root && root[0] && path_join(dir, sizeof(dir), root, ".ade\\skills"))
            skills_scan_dir(out, dir, SKILL_PROJECT);
    }
}
