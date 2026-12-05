// list: a directory's entries (folders marked with '/', file sizes), optionally two levels deep.
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 LIST_MAX_ENTRIES = 1000;
constexpr u32 LIST_MAX_IGNORE = 32;

struct ListWalk {
    const char* ignore[LIST_MAX_IGNORE];
    u32 ignore_count;
    u32 shown, hidden;
    ToolResult* out;
    const ToolCtx* ctx;
    const char* base;           // the listed folder
    bool filter;                // deny / ask read rules may hide entries
};
}  // namespace

// The walk entry's absolute path, for the permission rules (tool_walk_hides).
static void entry_abs(const char* base, const char* rel, char* out, u32 cap) {
    snprintf(out, cap, "%s\\%s", base, rel);
    for (char* c = out; *c; ++c)
        if (*c == '/') *c = '\\';
}

static void human_size(u64 n, char* out, u32 cap) {
    if (n < 1024) snprintf(out, cap, "%llu B", (unsigned long long)n);
    else if (n < 1024 * 1024) snprintf(out, cap, "%.1f KB", (double)n / 1024.0);
    else if (n < 1024ull * 1024 * 1024) snprintf(out, cap, "%.1f MB", (double)n / (1024.0 * 1024.0));
    else snprintf(out, cap, "%.1f GB", (double)n / (1024.0 * 1024.0 * 1024.0));
}

static WalkAction list_visit(void* user, const WalkEntry* e) {
    ListWalk* w = (ListWalk*)user;
    if (tool_cancelled(w->ctx)) return WALK_STOP;
    for (u32 i = 0; i < w->ignore_count; ++i)
        if (glob_match(w->ignore[i], e->name) || glob_match(w->ignore[i], e->rel)) return WALK_SKIP_DIR;
    if (w->filter) {
        char abs[PATH_CAP];
        entry_abs(w->base, e->rel, abs, sizeof(abs));
        if (tool_walk_hides(w->ctx, "list", abs)) return WALK_SKIP_DIR;
    }
    if (w->shown >= LIST_MAX_ENTRIES) {
        ++w->hidden;
        return e->is_dir ? WALK_SKIP_DIR : WALK_CONTINUE;
    }
    ++w->shown;
    for (u32 i = 0; i <= e->depth; ++i) tres_append(w->out, "  ", 2);
    tres_append(w->out, e->name, (u32)strlen(e->name));
    if (e->is_dir) {
        tres_append(w->out, e->is_link ? "/ (link)\n" : "/\n", e->is_link ? 9 : 2);
        // Never descend into the heavy / generated folders.
        if (str_ieq(e->name, ".git") || str_ieq(e->name, "node_modules")) return WALK_SKIP_DIR;
    } else {
        char size[32];
        human_size(e->size, size, sizeof(size));
        tres_printf(w->out, "  (%s)\n", size);
    }
    return WALK_CONTINUE;
}

static void run_list(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    char dir[PATH_CAP], shown[PATH_CAP];
    if (!tool_path(ctx, targ_path(a, o), true, dir, PATH_CAP, out)) return;
    tool_display_path(ctx, dir, shown, PATH_CAP);
    FsStat st;
    if (!fs_stat(dir, &st)) { tres_error(out, "Not found: %s", shown); return; }
    if (!st.is_dir) { tres_error(out, "%s is a file, not a directory: use read", shown); return; }
    u64 depth = 1;
    if (targ_has(a, o, "depth") && (!targ_u64(a, o, "depth", &depth) || depth < 1 || depth > 2)) {
        tres_error(out, "depth must be 1 or 2");
        return;
    }
    ListWalk w = {};
    w.out = out;
    w.ctx = ctx;
    w.base = dir;
    w.filter = tool_walk_filters(ctx, "list");
    const u32 ig = json_get(a, o, "ignore");
    if (json_kind(a, ig) == JSON_ARRAY)
        for (u32 n = a->nodes.data[ig].first; n != JSON_NONE && w.ignore_count < LIST_MAX_IGNORE; n = a->nodes.data[n].next)
            if (json_kind(a, n) == JSON_STRING) w.ignore[w.ignore_count++] = json_str(a, n);
    tres_printf(out, "%s/\n", shown);
    if (!fs_walk(dir, (u32)depth, list_visit, &w)) { tres_error(out, "Can't list %s", shown); return; }
    if (!w.shown) tres_printf(out, "  (empty)\n");
    if (w.hidden) tres_printf(out, "(%u more entries not shown; list a subfolder or use glob)\n", w.hidden);
}

static const ToolDef s_list = {
    "list",
    "Lists a folder: sub-folders end with '/', files show their size. depth 2 also lists the contents of each "
    "sub-folder (.git and node_modules are never expanded). ignore takes glob patterns matched against names "
    "(e.g. [\"*.obj\", \"build\"]). At most 1000 entries; use glob to find files by pattern across the tree.",
    R"J({"type":"object","properties":{)J"
    R"J("path":{"type":"string","description":"Folder to list (default: the project folder)"},)J"
    R"J("depth":{"type":"integer","description":"1 (default) or 2"},)J"
    R"J("ignore":{"type":"array","items":{"type":"string"},"description":"Glob patterns of names to leave out"}}})J",
    TOOL_READONLY,
    "path",
    run_list,
};
TOOL_REGISTER(s_list);
