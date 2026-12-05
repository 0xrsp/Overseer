// skill: loads an Agent Skill's instructions (SKILL.md body) or one of its other files (skills.h). Rescans the skill
// folders on every call, so skills added during a session are found.
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "core/str.h"
#include "project/skills.h"
#include <string.h>

namespace {
constexpr u32 SKILL_FILES_LISTED = 200;
constexpr u32 SKILL_WALK_DEPTH = 4;
constexpr u32 ROOTS_MAX = 32;

struct FileList {
    ToolResult* out;
    u32 count, skipped;
};
}  // namespace

static WalkAction list_file(void* user, const WalkEntry* e) {
    FileList* l = (FileList*)user;
    if (e->name[0] == '.') return e->is_dir ? WALK_SKIP_DIR : WALK_CONTINUE;
    if (e->is_dir || (e->depth == 0 && str_ieq(e->name, "SKILL.md"))) return WALK_CONTINUE;
    if (l->count == SKILL_FILES_LISTED) {
        ++l->skipped;
        return WALK_CONTINUE;
    }
    ++l->count;
    tres_printf(l->out, "%s- %s", l->count == 1 ? "" : "\n", e->rel);
    return WALK_CONTINUE;
}

static bool read_text(const char* path, Vec<char>* text, char* err, u32 cap) {
    Vec<char> raw = {};
    if (!fs_read(path, &raw, SKILL_FILE_MAX, err, cap)) {
        vec_free(&raw);
        return false;
    }
    TextFormat fmt;
    const bool ok = !text_is_binary(raw.data, raw.count) && text_decode(raw.data, raw.count, text, &fmt);
    if (!ok) str_copy(err, cap, "not a text file");
    else text_to_lf(text);
    vec_free(&raw);
    return ok;
}

static void shown_path(const char* p, char* out, u32 cap) {
    str_copy(out, cap, p);
    for (char* c = out; *c; ++c)
        if (*c == '\\') *c = '/';
}

static void run_skill(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    const char* name = targ_str(a, o, "name");
    if (!name || !*name) { tres_error(out, "Missing required argument: name"); return; }
    const char* roots[ROOTS_MAX];
    u32 nroots = 0;
    if (ctx->root) roots[nroots++] = ctx->root;
    for (u32 i = 0; i < ctx->extra_root_count && nroots < ROOTS_MAX; ++i) roots[nroots++] = ctx->extra_roots[i];
    SkillList list = {};
    skills_scan(roots, nroots, &list);
    const Skill* s = skill_find(&list, name);
    if (!s) {
        if (!list.items.count) {
            tres_error(out, "Unknown skill '%s': no skills are installed", name);
        } else {
            tres_error(out, "Unknown skill '%s'. Available skills:", name);
            for (u32 i = 0; i < list.items.count; ++i) tres_printf(out, "%s %s", i ? "," : "", list.items.data[i].name);
        }
        skills_free(&list);
        return;
    }
    char folder[PATH_CAP], path[PATH_CAP], shown[PATH_CAP], err[512] = "path too long";
    str_copy(folder, sizeof(folder), s->dir);
    shown_path(folder, shown, sizeof(shown));
    const char* file = targ_str(a, o, "file");
    Vec<char> text = {};
    if (file && *file) {
        char real[PATH_CAP];
        // Links inside a (project) skill folder must not lead out of it: the skill tool runs without a prompt.
        if (!path_resolve(folder, file, path, sizeof(path)) || !path_inside(path, folder) || !fs_confine(folder, path, real, sizeof(real))) {
            tres_error(out, "Invalid file '%s': give a path relative to the skill folder (%s)", file, shown);
        } else if (!read_text(path, &text, err, sizeof(err))) {
            tres_error(out, "Can't read %s from skill %s: %s", file, s->name, err);
        } else {
            tres_append(out, text.data, text.count);
        }
    } else if (!path_resolve(folder, "SKILL.md", path, sizeof(path)) || !read_text(path, &text, err, sizeof(err))) {
        tres_error(out, "Can't read %s/SKILL.md: %s", shown, err);
    } else {
        SkillMeta m;
        const u32 body = skill_parse_frontmatter(text.data, text.count, &m) ? m.body_offset : 0;
        u32 b = body < text.count ? body : text.count;
        while (b < text.count && text.data[b] == '\n') ++b;
        tres_printf(out, "Skill %s (folder: %s)\n\n", s->name, shown);
        tres_append(out, text.data + b, text.count - b);
        FileList fl = { out, 0, 0 };
        const u32 before = out->text.count;
        tres_printf(out, "\n\nOther files in this skill (relative to its folder; load one with the skill tool's file "
                         "argument, or run scripts from the folder):\n");
        const u32 header_end = out->text.count;
        fs_walk(folder, SKILL_WALK_DEPTH, list_file, &fl);
        if (out->text.count == header_end) {    // no other files
            out->text.count = before;
            out->text.data[before] = 0;
        }
        if (fl.skipped) tres_printf(out, "\n- (%u more files not listed)", fl.skipped);
    }
    vec_free(&text);
    skills_free(&list);
}

static const ToolDef s_skill = {
    "skill",
    "Loads a skill: instructions for a specific kind of task, listed under Skills in the system prompt. Call it with "
    "the skill's name before starting a task that matches its description, then follow the instructions. The result "
    "lists the skill's other files; pass one as `file` (relative to the skill folder) to read it.",
    R"J({"type":"object","properties":{)J"
    R"J("name":{"type":"string","description":"Skill name from the Skills list"},)J"
    R"J("file":{"type":"string","description":"Optional: a file inside the skill folder to read instead of SKILL.md"}},)J"
    R"J("required":["name"]})J",
    TOOL_READONLY,
    nullptr,
    run_skill,
};
TOOL_REGISTER(s_skill);
