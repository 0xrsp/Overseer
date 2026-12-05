// Tool table: registration, lookup, provider specs, argument / result helpers (see tool.h).
#include "agent/fsutil.h"
#include "agent/glob.h"
#include "agent/perm.h"
#include "agent/tool.h"
#include "zc/str.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 TOOL_MAX = 64;
}  // namespace

static const ToolDef* s_tools[TOOL_MAX];
static u32 s_tool_count;

void tool_register(const ToolDef* d) {
    if (s_tool_count == TOOL_MAX || tool_find(d->name)) return;
    u32 i = s_tool_count++;
    while (i > 0 && strcmp(s_tools[i - 1]->name, d->name) > 0) {
        s_tools[i] = s_tools[i - 1];
        --i;
    }
    s_tools[i] = d;
}

const ToolDef* tool_find(const char* name) {
    for (u32 i = 0; i < s_tool_count; ++i)
        if (!strcmp(s_tools[i]->name, name)) return s_tools[i];
    return nullptr;
}

u32 tool_count() { return s_tool_count; }
const ToolDef* tool_at(u32 i) { return i < s_tool_count ? s_tools[i] : nullptr; }

u32 tools_specs(ToolSpec* out, u32 cap, u32 exclude_flags) {
    u32 n = 0;
    for (u32 i = 0; i < s_tool_count && n < cap; ++i) {
        const ToolDef* d = s_tools[i];
        if (d->flags & exclude_flags) continue;
        out[n++] = { d->name, d->description, d->schema_json };
    }
    return n;
}

void tool_result_free(ToolResult* r) {
    vec_free(&r->text);
    vec_free(&r->image_b64);
    vec_free(&r->changed);
    *r = {};
}

void tool_run(const ToolDef* d, ToolCtx* ctx, const char* args_json, u32 len, ToolResult* out) {
    JsonDoc doc = {};
    if (!len || !args_json) {
        args_json = "{}";
        len = 2;
    }
    if (!json_parse(&doc, args_json, len)) {
        tres_error(out, "Invalid arguments JSON for %s: %s", d->name, doc.err);
    } else if (json_kind(&doc, 0) != JSON_OBJECT) {
        tres_error(out, "Arguments for %s must be a JSON object", d->name);
    } else {
        d->run(ctx, &doc, 0, out);
        if (!out->text.count) tres_append(out, "(no output)", 11);
    }
    json_free(&doc);
}

void tool_perm_request(const ToolDef* d, const JsonDoc* args, u32 obj, PermRequest* req) {
    *req = {};
    req->tool = d->name;
    req->flags = d->flags;
    if (!d->subject_arg) return;
    if (!strcmp(d->subject_arg, "command")) {
        req->command = targ_str(args, obj, "command");
        if (!req->command) req->command = "";
        req->path = targ_str(args, obj, "cwd");
    } else if (!strcmp(d->subject_arg, "path")) {
        req->path = targ_path(args, obj);
        if (!req->path || !*req->path) req->path = ".";      // default: the root
    } else {
        req->path = targ_str(args, obj, d->subject_arg);
    }
}

// ---- arguments ----

const char* targ_str(const JsonDoc* a, u32 obj, const char* key, u32* len) {
    const u32 n = json_get(a, obj, key);
    if (n == JSON_NONE || json_kind(a, n) != JSON_STRING) return nullptr;
    if (len) *len = a->nodes.data[n].len;
    return json_str(a, n);
}

bool targ_u64(const JsonDoc* a, u32 obj, const char* key, u64* out) {
    const u32 n = json_get(a, obj, key);
    if (n == JSON_NONE) return false;
    if (json_kind(a, n) == JSON_NUMBER) {
        // Accept integral floats like 120.0 too.
        const f64 v = a->nodes.data[n].num;
        if (v < 0 || v > 1e15 || v != (f64)(u64)v) return false;
        *out = (u64)v;
        return true;
    }
    return json_u64(a, n, out);
}

bool targ_has(const JsonDoc* a, u32 obj, const char* key) {
    const u32 n = json_get(a, obj, key);
    return n != JSON_NONE && json_kind(a, n) != JSON_NULL;
}

bool targ_bool(const JsonDoc* a, u32 obj, const char* key, bool def) {
    const u32 n = json_get(a, obj, key);
    bool v;
    if (json_bool(a, n, &v)) return v;
    const char* s = json_kind(a, n) == JSON_STRING ? json_str(a, n) : "";
    if (str_ieq(s, "true")) return true;
    if (str_ieq(s, "false")) return false;
    return def;
}

const char* targ_path(const JsonDoc* a, u32 obj) {
    const char* p = targ_str(a, obj, "path");
    return p ? p : targ_str(a, obj, "file_path");
}

// ---- results ----

void tres_append(ToolResult* r, const char* s, u32 len) { buf_append(&r->text, s, len); }

void tres_printf(ToolResult* r, const char* fmt, ...) {
    char small[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((u32)n < sizeof(small)) {
        buf_append(&r->text, small, (u32)n);
        return;
    }
    char* big = (char*)malloc((size_t)n + 1);
    if (!big) return;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    buf_append(&r->text, big, (u32)n);
    free(big);
}

void tres_error(ToolResult* r, const char* fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    r->text.count = 0;
    buf_append(&r->text, msg, (u32)strlen(msg));
    r->is_error = true;
}

void tres_changed(ToolResult* r, const char* path) {
    for (const char* p = r->changed.data; p && p < r->changed.data + r->changed.count; p += strlen(p) + 1)
        if (path_equal(p, path)) return;
    buf_append(&r->changed, path, (u32)strlen(path) + 1);   // keeps the NUL as the separator
    ++r->changed_count;
}

// ---- paths ----

bool tool_cancelled(const ToolCtx* ctx) { return ctx->cancel && *ctx->cancel; }

bool tool_in_roots(const ToolCtx* ctx, const char* abs) {
    if (ctx->root && path_inside(abs, ctx->root)) return true;
    for (u32 i = 0; i < ctx->extra_root_count; ++i)
        if (ctx->extra_roots[i] && path_inside(abs, ctx->extra_roots[i])) return true;
    return false;
}

bool tool_confined(const ToolCtx* ctx, const char* abs) {
    char real[PATH_CAP];
    if (ctx->root && path_inside(abs, ctx->root) && fs_confine(ctx->root, abs, real, sizeof(real))) return true;
    for (u32 i = 0; i < ctx->extra_root_count; ++i)
        if (ctx->extra_roots[i] && path_inside(abs, ctx->extra_roots[i]) && fs_confine(ctx->extra_roots[i], abs, real, sizeof(real)))
            return true;
    return false;
}

static PermPolicy walk_policy(const ToolCtx* ctx) {
    PermPolicy p = {};
    p.rules = ctx->rules;
    p.rule_count = ctx->rule_count;
    p.root = ctx->root;
    p.extra_roots = ctx->extra_roots;
    p.extra_root_count = ctx->extra_root_count;
    return p;
}

bool tool_walk_filters(const ToolCtx* ctx, const char* tool) {
    const PermPolicy p = walk_policy(ctx);
    return ctx->rule_count && perm_walk_filters(&p, tool);
}

bool tool_walk_hides(const ToolCtx* ctx, const char* tool, const char* abs_path) {
    const PermPolicy p = walk_policy(ctx);
    return ctx->rule_count && perm_walk_hides(&p, tool, abs_path);
}

bool tool_path(const ToolCtx* ctx, const char* arg, bool allow_empty, char* out, u32 cap, ToolResult* res) {
    if (!arg || !*arg) {
        if (allow_empty && ctx->root) return str_copy(out, cap, ctx->root) > 0;
        tres_error(res, "Missing required argument: path");
        return false;
    }
    if (!path_resolve(ctx->root, arg, out, cap)) {
        tres_error(res, "Invalid path: %s (use an absolute path or one relative to the project folder; no wildcards)", arg);
        return false;
    }
    if (!ctx->allow_outside && !tool_in_roots(ctx, out)) {
        tres_error(res, "Path is outside the project folders: %s (not approved)", out);
        return false;
    }
    if (!ctx->allow_outside && !tool_confined(ctx, out)) {
        tres_error(res, "Path leads outside the project folders through a link (junction / symlink): %s (not approved)", out);
        return false;
    }
    return true;
}

void tool_display_path(const ToolCtx* ctx, const char* abs, char* out, u32 cap) {
    if (ctx->root && path_relative(ctx->root, abs, out, cap)) return;
    str_copy(out, cap, abs);
}
