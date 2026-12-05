// grep: content search through ripgrep (bundled bin_dir or PATH); a built-in line-by-line search with the regex
// subset from glob.h when rg is missing.
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u64 GREP_HEAD_DEFAULT = 250;
constexpr u64 GREP_CONTEXT_MAX = 20;
constexpr u32 GREP_OUT_CAP = 256 * 1024;
constexpr f64 GREP_TIMEOUT_S = 60.0;
constexpr u64 GREP_FILE_MAX = 8 * MiB;
constexpr u32 GREP_VISIT_MAX = 100000;
constexpr u32 GREP_LINE_SHOWN = 500;

enum GrepMode : u8 { GM_FILES, GM_CONTENT, GM_COUNT };

struct GrepArgs {
    const char* pattern;
    char path[PATH_CAP];        // absolute file or folder
    bool path_is_file;
    const char* glob;
    const char* type;
    u8 mode;
    bool icase, multiline;
    u64 before, after;
    u64 head_limit;             // output lines, 0 = no limit
};

// Fallback search state.
struct Search {
    const GrepArgs* g;
    const ToolCtx* ctx;
    Regex* re;
    const char* const* exts;    // type filter: extensions (null = any)
    Vec<char>* out;
    u64 lines_out;
    u32 visited;
    bool full, truncated;
    Vec<char> data;
    Vec<u32> starts;            // line start offsets of the current file
};

struct TypeRow {
    const char* type;
    const char* exts[8];
};
}  // namespace

static const TypeRow s_types[] = {
    { "c", { ".c", ".h", nullptr } },
    { "cpp", { ".cpp", ".cc", ".cxx", ".hpp", ".hh", ".hxx", ".h", ".inl" } },
    { "cs", { ".cs", nullptr } },
    { "css", { ".css", ".scss", ".sass", ".less", nullptr } },
    { "go", { ".go", nullptr } },
    { "html", { ".html", ".htm", nullptr } },
    { "java", { ".java", nullptr } },
    { "js", { ".js", ".mjs", ".cjs", ".jsx", nullptr } },
    { "json", { ".json", nullptr } },
    { "md", { ".md", ".markdown", nullptr } },
    { "py", { ".py", ".pyi", nullptr } },
    { "rust", { ".rs", nullptr } },
    { "sh", { ".sh", ".bash", nullptr } },
    { "ts", { ".ts", ".tsx", ".mts", ".cts", nullptr } },
    { "yaml", { ".yaml", ".yml", nullptr } },
};

static void out_line(Search* s, const char* fmt, ...);

// ---- ripgrep ----

static bool rg_args(const GrepArgs* g, const ToolCtx* ctx, const char* rg, Vec<char>* cmd) {
    cmdline_arg(cmd, rg);
    const char* fixed[] = { "--no-config", "--color=never", "--no-messages", "--path-separator", "/", "--max-columns", "500",
                            "--max-columns-preview" };
    for (const char* f : fixed) cmdline_arg(cmd, f);
    if (g->mode == GM_FILES) { cmdline_arg(cmd, "--files-with-matches"); cmdline_arg(cmd, "--sortr=modified"); }
    else if (g->mode == GM_COUNT) cmdline_arg(cmd, "--count");
    else { cmdline_arg(cmd, "--line-number"); cmdline_arg(cmd, "--no-heading"); cmdline_arg(cmd, "--with-filename"); }
    if (g->icase) cmdline_arg(cmd, "--ignore-case");
    if (g->multiline) { cmdline_arg(cmd, "--multiline"); cmdline_arg(cmd, "--multiline-dotall"); }
    char num[32];
    if (g->mode == GM_CONTENT && g->before) { snprintf(num, sizeof(num), "%llu", (unsigned long long)g->before); cmdline_arg(cmd, "-B"); cmdline_arg(cmd, num); }
    if (g->mode == GM_CONTENT && g->after) { snprintf(num, sizeof(num), "%llu", (unsigned long long)g->after); cmdline_arg(cmd, "-A"); cmdline_arg(cmd, num); }
    if (g->glob && *g->glob) { cmdline_arg(cmd, "--glob"); cmdline_arg(cmd, g->glob); }
    if (g->type && *g->type) { cmdline_arg(cmd, "--type"); cmdline_arg(cmd, g->type); }
    cmdline_arg(cmd, "--regexp");
    cmdline_arg(cmd, g->pattern);
    if (!ctx->root || !path_equal(g->path, ctx->root)) {
        char rel[PATH_CAP];
        tool_display_path(ctx, g->path, rel, PATH_CAP);
        cmdline_arg(cmd, "--");
        cmdline_arg(cmd, rel);
    }
    return true;
}

// Copies at most head_limit lines of `text` into the result.
static void emit_limited(const char* text, u32 len, u64 head_limit, ToolResult* out) {
    u64 lines = 0;
    u32 i = 0;
    while (i < len) {
        const char* nl = (const char*)memchr(text + i, '\n', len - i);
        const u32 end = nl ? (u32)(nl - text) : len;
        if (head_limit && lines == head_limit) {
            u64 rest = 0;
            for (u32 k = i; k < len; ++k)
                if (text[k] == '\n') ++rest;
            if (len && text[len - 1] != '\n') ++rest;
            tres_printf(out, "(%llu more lines not shown; raise head_limit or narrow the search)\n", (unsigned long long)rest);
            return;
        }
        u32 e = end;
        if (e > i && text[e - 1] == '\r') --e;
        tres_append(out, text + i, e - i);
        tres_append(out, "\n", 1);
        ++lines;
        i = end + 1;
    }
}

static void grep_rg(ToolCtx* ctx, const GrepArgs* g, const char* rg, ToolResult* out) {
    Vec<char> cmd = {};
    rg_args(g, ctx, rg, &cmd);
    ProcOpts po = {};
    po.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    po.cmdline = cmd.data;
    po.cwd = ctx->root;
    po.head_cap = GREP_OUT_CAP;
    po.tail_cap = 256;
    Proc p;
    char err[512];
    if (!proc_spawn(&p, &po, err, sizeof(err))) {
        vec_free(&cmd);
        tres_error(out, "Can't run ripgrep: %s", err);
        return;
    }
    vec_free(&cmd);
    const f64 start = timer_now();
    i32 code = 0;
    bool done = false, timed_out = false;
    while (!(done = proc_wait(&p, 50, &code))) {
        if (tool_cancelled(ctx) || timer_now() - start > GREP_TIMEOUT_S) { timed_out = true; break; }
    }
    if (done) proc_wait_output(&p, 1000);
    proc_kill(&p);
    proc_wait_output(&p, 2000);
    Vec<char> text = {};
    proc_take(&p, &text);
    proc_close(&p);
    if (code == 1 && !timed_out) {
        tres_printf(out, "No matches found");
    } else if (code == 2 && !timed_out) {
        tres_error(out, "ripgrep error: %.*s", (int)(text.count > 2000 ? 2000 : text.count), text.data ? text.data : "");
    } else {
        emit_limited(text.data ? text.data : "", text.count, g->head_limit, out);
        if (timed_out) tres_printf(out, "(search stopped after %.0f s; results are incomplete)\n", GREP_TIMEOUT_S);
    }
    vec_free(&text);
}

// ---- built-in search ----

static void out_line(Search* s, const char* fmt, ...) {
    if (s->full) return;
    if ((s->g->head_limit && s->lines_out >= s->g->head_limit) || s->out->count > GREP_OUT_CAP) {
        s->full = true;
        return;
    }
    char line[GREP_LINE_SHOWN + PATH_CAP + 64];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((u32)n >= sizeof(line)) n = sizeof(line) - 1;
    buf_append(s->out, line, (u32)n);
    buf_append(s->out, "\n", 1);
    ++s->lines_out;
}

static bool ext_ok(const Search* s, const char* name) {
    if (!s->exts) return true;
    const char* dot = strrchr(name, '.');
    if (!dot) return false;
    for (u32 i = 0; i < 8 && s->exts[i]; ++i)
        if (str_ieq(dot, s->exts[i])) return true;
    return false;
}

static u32 shown_len(const char* s, u32 len) {
    if (len <= GREP_LINE_SHOWN) return len;
    u32 n = GREP_LINE_SHOWN;
    while (n && ((u8)s[n] & 0xC0) == 0x80) --n;
    return n;
}

static void search_file(Search* s, const char* abs, const char* shown) {
    char err[256];
    FsStat st;
    if (!fs_stat(abs, &st) || st.size > GREP_FILE_MAX) return;
    if (!fs_read(abs, &s->data, GREP_FILE_MAX, err, sizeof(err)) || text_is_binary(s->data.data, s->data.count)) return;
    const char* d = s->data.data ? s->data.data : "";
    const u32 len = s->data.count;
    s->starts.count = 0;
    for (u32 i = 0; i < len;) {
        vec_push(&s->starts, i);
        const char* nl = (const char*)memchr(d + i, '\n', len - i);
        i = nl ? (u32)(nl - d) + 1 : len;
    }
    const u32 nlines = s->starts.count;
    u64 count = 0;
    i64 last_out = -1;      // last line printed (content mode)
    for (u32 ln = 0; ln < nlines && !s->full; ++ln) {
        const u32 a = s->starts.data[ln];
        u32 b = ln + 1 < nlines ? s->starts.data[ln + 1] : len;
        while (b > a && (d[b - 1] == '\n' || d[b - 1] == '\r')) --b;
        if (!re_search(s->re, d + a, b - a)) continue;
        ++count;
        if (s->g->mode == GM_FILES) { out_line(s, "%s", shown); return; }
        if (s->g->mode == GM_COUNT) continue;
        const i64 from = (i64)ln - (i64)s->g->before > last_out + 1 ? (i64)ln - (i64)s->g->before : last_out + 1;
        if (last_out >= 0 && from > last_out + 1) out_line(s, "--");
        for (i64 k = from; k <= (i64)ln + (i64)s->g->after && k < (i64)nlines; ++k) {
            if (k <= last_out) continue;
            const u32 ka = s->starts.data[k];
            u32 kb = k + 1 < nlines ? s->starts.data[k + 1] : len;
            while (kb > ka && (d[kb - 1] == '\n' || d[kb - 1] == '\r')) --kb;
            // Lines after the match that match too are printed by their own iteration (with ':').
            if (k > (i64)ln) {
                if (re_search(s->re, d + ka, kb - ka)) break;
            }
            out_line(s, "%s%c%lld%c%.*s", shown, k == (i64)ln ? ':' : '-', (long long)k + 1, k == (i64)ln ? ':' : '-',
                     (int)shown_len(d + ka, kb - ka), d + ka);
            last_out = k;
        }
    }
    if (s->g->mode == GM_COUNT && count) out_line(s, "%s:%llu", shown, (unsigned long long)count);
}

static WalkAction search_visit(void* user, const WalkEntry* e) {
    Search* s = (Search*)user;
    if (s->full || tool_cancelled(s->ctx)) return WALK_STOP;
    if (++s->visited > GREP_VISIT_MAX) { s->truncated = true; return WALK_STOP; }
    char abs[PATH_CAP], shown[PATH_CAP];
    snprintf(abs, PATH_CAP, "%s\\%s", s->g->path, e->rel);
    for (char* c = abs; *c; ++c)
        if (*c == '/') *c = '\\';
    if (e->is_dir) {
        if (e->name[0] == '.' || str_ieq(e->name, "node_modules")) return WALK_SKIP_DIR;
        return tool_walk_hides(s->ctx, "grep", abs) ? WALK_SKIP_DIR : WALK_CONTINUE;
    }
    // File symlinks may point anywhere (ripgrep doesn't follow them either).
    if (e->is_link || e->name[0] == '.' || !ext_ok(s, e->name)) return WALK_CONTINUE;
    if (s->g->glob && *s->g->glob && !glob_match(s->g->glob, strpbrk(s->g->glob, "/\\") ? e->rel : e->name)) return WALK_CONTINUE;
    if (tool_walk_hides(s->ctx, "grep", abs)) return WALK_CONTINUE;     // a deny / ask read rule covers it
    tool_display_path(s->ctx, abs, shown, PATH_CAP);
    search_file(s, abs, shown);
    return s->full ? WALK_STOP : WALK_CONTINUE;
}

static void grep_builtin(ToolCtx* ctx, const GrepArgs* g, ToolResult* out) {
    Regex* re = (Regex*)malloc(sizeof(Regex));
    if (!re) { tres_error(out, "out of memory"); return; }
    char err[256];
    if (!re_compile(re, g->pattern, g->icase, err, sizeof(err))) {
        free(re);
        tres_error(out, "Invalid pattern for the built-in search (ripgrep is not available): %s", err);
        return;
    }
    Search s = {};
    s.g = g;
    s.ctx = ctx;
    s.re = re;
    s.out = &out->text;
    if (g->type && *g->type) {
        for (const TypeRow& t : s_types)
            if (str_ieq(t.type, g->type)) s.exts = t.exts;
        if (!s.exts) {
            free(re);
            tres_error(out, "Unknown type \"%s\" (ripgrep is not available; use glob instead, e.g. \"*.ext\")", g->type);
            return;
        }
    }
    if (g->path_is_file) {
        char shown[PATH_CAP];
        tool_display_path(ctx, g->path, shown, PATH_CAP);
        search_file(&s, g->path, shown);
    } else {
        fs_walk(g->path, 64, search_visit, &s);
    }
    if (!s.lines_out) tres_printf(out, "No matches found\n");
    if (s.full) tres_printf(out, "(output limit reached; raise head_limit or narrow the search)\n");
    if (s.truncated) tres_printf(out, "(search stopped after %u files; narrow the path)\n", GREP_VISIT_MAX);
    if (g->multiline) tres_printf(out, "(note: multiline matching needs ripgrep; lines were matched one at a time)\n");
    vec_free(&s.data);
    vec_free(&s.starts);
    free(re);
}

// ---- tool ----

static u64 ctx_arg(const JsonDoc* a, u32 o, const char* k1, const char* k2) {
    u64 v = 0;
    if (!targ_u64(a, o, k1, &v)) targ_u64(a, o, k2, &v);
    return v > GREP_CONTEXT_MAX ? GREP_CONTEXT_MAX : v;
}

static void run_grep(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    GrepArgs g = {};
    g.pattern = targ_str(a, o, "pattern");
    if (!g.pattern || !*g.pattern) { tres_error(out, "Missing required argument: pattern"); return; }
    if (!tool_path(ctx, targ_path(a, o), true, g.path, PATH_CAP, out)) return;
    FsStat st;
    if (!fs_stat(g.path, &st)) { tres_error(out, "Path not found: %s", g.path); return; }
    g.path_is_file = !st.is_dir;
    g.glob = targ_str(a, o, "glob");
    g.type = targ_str(a, o, "type");
    const char* mode = targ_str(a, o, "output_mode");
    g.mode = !mode || !strcmp(mode, "files_with_matches") ? GM_FILES : !strcmp(mode, "content") ? GM_CONTENT : !strcmp(mode, "count") ? GM_COUNT : 255;
    if (g.mode == 255) { tres_error(out, "output_mode must be content, files_with_matches or count"); return; }
    g.icase = targ_bool(a, o, "case_insensitive", false) || targ_bool(a, o, "-i", false);
    g.multiline = targ_bool(a, o, "multiline", false);
    const u64 c = ctx_arg(a, o, "context", "-C");
    g.before = targ_has(a, o, "before") || targ_has(a, o, "-B") ? ctx_arg(a, o, "before", "-B") : c;
    g.after = targ_has(a, o, "after") || targ_has(a, o, "-A") ? ctx_arg(a, o, "after", "-A") : c;
    g.head_limit = GREP_HEAD_DEFAULT;
    if (targ_has(a, o, "head_limit") && !targ_u64(a, o, "head_limit", &g.head_limit)) { tres_error(out, "head_limit must be a number"); return; }

    char rg[PATH_CAP];
    // ripgrep can't apply our deny / ask read rules to what it finds: with such rules the built-in search runs.
    if (!tool_walk_filters(ctx, "grep") && proc_find_exe("rg.exe", ctx->bin_dir, rg, PATH_CAP)) grep_rg(ctx, &g, rg, out);
    else grep_builtin(ctx, &g, out);
}

static const ToolDef s_grep = {
    "grep",
    "Searches file contents with a regular expression (ripgrep syntax), skipping .gitignored, hidden and binary files. "
    "output_mode: files_with_matches (default; file paths, newest first), content (matching lines as path:line:text; "
    "before / after / context add surrounding lines) or count (matches per file). Narrow with path, glob (\"*.ts\", "
    "\"src/**/*.{c,h}\") or type (js, ts, py, rust, go, cpp, ...). Results stop at head_limit lines (default 250; 0 = no "
    "limit). Escape regex characters for literal text (\"foo\\\\(\" to find \"foo(\"). multiline lets . and patterns "
    "span lines. If ripgrep is unavailable a built-in search runs instead: same regex basics (literals, . [] \\d \\w "
    "\\s \\b ^ $ ( ) | * + ? {n,m}), line by line, no multiline. Use this instead of grep / rg in the shell.",
    R"J({"type":"object","properties":{)J"
    R"J("pattern":{"type":"string","description":"Regular expression to search for"},)J"
    R"J("path":{"type":"string","description":"File or folder to search (default: the project folder)"},)J"
    R"J("glob":{"type":"string","description":"Only files matching this glob, e.g. *.js or src/**/*.{ts,tsx}"},)J"
    R"J("type":{"type":"string","description":"Only files of this type: js, ts, py, rust, go, cpp, c, java, cs, md, json, ..."},)J"
    R"J("output_mode":{"type":"string","enum":["files_with_matches","content","count"],"description":"Default files_with_matches"},)J"
    R"J("case_insensitive":{"type":"boolean","description":"Ignore case"},)J"
    R"J("context":{"type":"integer","description":"Lines of context around each match (content mode)"},)J"
    R"J("before":{"type":"integer","description":"Lines of context before each match (content mode)"},)J"
    R"J("after":{"type":"integer","description":"Lines of context after each match (content mode)"},)J"
    R"J("head_limit":{"type":"integer","description":"Maximum output lines (default 250, 0 = no limit)"},)J"
    R"J("multiline":{"type":"boolean","description":"Let matches span lines (. matches newlines)"}},)J"
    R"J("required":["pattern"]})J",
    TOOL_READONLY,
    "path",
    run_grep,
};
TOOL_REGISTER(s_grep);
