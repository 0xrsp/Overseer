// glob: files matching a glob pattern, newest first.
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "core/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 GLOB_RESULT_MAX = 200;
constexpr u32 GLOB_VISIT_MAX = 200000;

struct Hit {
    u64 mtime;
    u32 rel;        // offset in GlobWalk.strs
};

struct GlobWalk {
    const char* pattern;        // relative to the walk root
    bool want_git, want_modules;
    Vec<Hit> hits;
    Vec<char> strs;
    u32 visited;
    bool truncated;
    const ToolCtx* ctx;
    const char* base;           // the walk root
    bool filter;                // deny / ask read rules may hide entries
};
}  // namespace

// The walk entry's absolute path, for the permission rules (tool_walk_hides).
static void entry_abs(const char* base, const char* rel, char* out, u32 cap) {
    snprintf(out, cap, "%s\\%s", base, rel);
    for (char* c = out; *c; ++c)
        if (*c == '/') *c = '\\';
}

static bool contains_ci(const char* s, const char* sub) {
    const size_t n = strlen(sub);
    for (; *s; ++s)
        if (!_strnicmp(s, sub, n)) return true;
    return false;
}

static WalkAction glob_visit(void* user, const WalkEntry* e) {
    GlobWalk* w = (GlobWalk*)user;
    if (++w->visited > GLOB_VISIT_MAX || tool_cancelled(w->ctx)) { w->truncated = true; return WALK_STOP; }
    char abs[PATH_CAP];
    if (w->filter) entry_abs(w->base, e->rel, abs, sizeof(abs));
    if (e->is_dir) {
        if (!w->want_git && str_ieq(e->name, ".git")) return WALK_SKIP_DIR;
        if (!w->want_modules && str_ieq(e->name, "node_modules")) return WALK_SKIP_DIR;
        return w->filter && tool_walk_hides(w->ctx, "glob", abs) ? WALK_SKIP_DIR : WALK_CONTINUE;
    }
    if (!glob_match(w->pattern, e->rel)) return WALK_CONTINUE;
    if (w->filter && tool_walk_hides(w->ctx, "glob", abs)) return WALK_CONTINUE;
    Hit* h = vec_push(&w->hits);
    if (!h) return WALK_STOP;
    h->mtime = e->mtime;
    h->rel = w->strs.count;
    buf_append(&w->strs, e->rel, (u32)strlen(e->rel) + 1);
    return WALK_CONTINUE;
}

static int by_mtime_desc(const void* a, const void* b) {
    const u64 x = ((const Hit*)a)->mtime, y = ((const Hit*)b)->mtime;
    return x < y ? 1 : x > y ? -1 : 0;
}

// A path the pattern names (its literal folder, or the whole pattern without wildcards): inside the roots, or inside
// `dir` when the user approved that folder outside them. Never touched otherwise ("//server/share/x" would send
// NTLM credentials).
static bool may_walk(const ToolCtx* ctx, const char* dir, const char* abs) {
    if (ctx->allow_outside && path_inside(abs, dir)) return true;
    return tool_in_roots(ctx, abs) && tool_confined(ctx, abs);
}

static void run_glob(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    const char* pattern = targ_str(a, o, "pattern");
    if (!pattern || !*pattern) { tres_error(out, "Missing required argument: pattern"); return; }
    if (strlen(pattern) >= PATH_CAP / 2) { tres_error(out, "pattern too long"); return; }
    char dir[PATH_CAP];
    if (!tool_path(ctx, targ_path(a, o), true, dir, PATH_CAP, out)) return;

    // Split off the literal leading directories ("src/app/**/*.cpp" walks src/app only; absolute patterns work too).
    const char* magic = strpbrk(pattern, "*?[{");
    char prefix[PATH_CAP] = "";
    const char* rest = pattern;
    if (magic) {
        const char* sep = nullptr;
        for (const char* q = pattern; q < magic; ++q)
            if (*q == '/' || *q == '\\') sep = q;
        if (sep) {
            const u32 n = (u32)(sep - pattern);
            memcpy(prefix, pattern, n);
            prefix[n] = 0;
            if (n && prefix[n - 1] == ':') str_append(prefix, PATH_CAP, "/");
            if (!n) str_copy(prefix, PATH_CAP, "/");
            rest = sep + 1;
        }
    } else {
        // No wildcards: a plain path.
        char abs[PATH_CAP], shown[PATH_CAP];
        FsStat st;
        if (!path_resolve(dir, pattern, abs, PATH_CAP)) { tres_printf(out, "No files found"); return; }
        if (!may_walk(ctx, dir, abs)) { tres_error(out, "Pattern points outside the project folders: %s", abs); return; }
        if (fs_stat(abs, &st) && !st.is_dir) {
            tool_display_path(ctx, abs, shown, PATH_CAP);
            tres_printf(out, "%s\n", shown);
        } else {
            tres_printf(out, "No files found");
        }
        return;
    }
    char base[PATH_CAP];
    if (prefix[0]) {
        if (!path_resolve(dir, prefix, base, PATH_CAP)) { tres_error(out, "Invalid pattern directory: %s", prefix); return; }
        if (!may_walk(ctx, dir, base)) { tres_error(out, "Pattern points outside the project folders: %s", base); return; }
    } else {
        str_copy(base, PATH_CAP, dir);
    }
    FsStat st;
    if (!fs_stat(base, &st) || !st.is_dir) { tres_printf(out, "No files found (directory does not exist)"); return; }

    GlobWalk w = {};
    w.pattern = rest;
    w.want_git = contains_ci(pattern, ".git");
    w.want_modules = contains_ci(pattern, "node_modules");
    w.ctx = ctx;
    w.base = base;
    w.filter = tool_walk_filters(ctx, "glob");
    fs_walk(base, 64, glob_visit, &w);
    if (!w.hits.count) {
        tres_printf(out, "No files found%s", w.truncated ? " (search stopped early: too many files; narrow the pattern)" : "");
    } else {
        qsort(w.hits.data, w.hits.count, sizeof(Hit), by_mtime_desc);
        const u32 n = w.hits.count < GLOB_RESULT_MAX ? w.hits.count : GLOB_RESULT_MAX;
        for (u32 i = 0; i < n; ++i) {
            char abs[PATH_CAP], shown[PATH_CAP];
            snprintf(abs, PATH_CAP, "%s%s%s", base, base[strlen(base) - 1] == '\\' ? "" : "\\", w.strs.data + w.hits.data[i].rel);
            for (char* c = abs; *c; ++c)
                if (*c == '/') *c = '\\';
            tool_display_path(ctx, abs, shown, PATH_CAP);
            tres_printf(out, "%s\n", shown);
        }
        if (w.hits.count > n) tres_printf(out, "(%u more files not shown; use a more specific pattern)\n", w.hits.count - n);
        if (w.truncated) tres_printf(out, "(search stopped early after %u entries; results may be incomplete)\n", GLOB_VISIT_MAX);
    }
    vec_free(&w.hits);
    vec_free(&w.strs);
}

static const ToolDef s_glob = {
    "glob",
    "Finds files by name pattern, newest first (at most 200). Patterns: * and ? within a name, ** for any number of "
    "folders, [abc], {a,b}; matching is case-insensitive. \"*.ts\" only matches the top folder; use \"**/*.ts\" to "
    "search everywhere, \"src/**/*.test.{js,ts}\" for a subtree. .git and node_modules are skipped unless the pattern "
    "names them. Use grep to search file contents.",
    R"J({"type":"object","properties":{)J"
    R"J("pattern":{"type":"string","description":"Glob pattern, e.g. **/*.cpp"},)J"
    R"J("path":{"type":"string","description":"Folder to search in (default: the project folder)"}},)J"
    R"J("required":["pattern"]})J",
    TOOL_READONLY,
    "path",
    run_glob,
};
TOOL_REGISTER(s_glob);
