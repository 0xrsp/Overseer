// Security review: deny / ask read rules also hold for grep / glob / list walks started from a parent folder.
#include "agent/fsutil.h"
#include "agent/perm.h"
#include "agent/tool.h"
#include "core/str.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static void walk_put(const char* root, const char* rel, const char* text) {
    char path[PATH_CAP], dir[PATH_CAP], err[256];
    snprintf(path, PATH_CAP, "%s\\%s", root, rel);
    str_copy(dir, PATH_CAP, path);
    char* slash = strrchr(dir, '\\');
    if (slash) *slash = 0;
    fs_mkdirs(dir, err, sizeof(err));
    CHECKF(fs_write_atomic(path, text, (u32)strlen(text), err, sizeof(err)), "put %s: %s", path, err);
}

static bool walk_run(ToolCtx* ctx, const char* tool, const char* json, ToolResult* r) {
    tool_result_free(r);
    const ToolDef* d = tool_find(tool);
    if (!d) return false;
    tool_run(d, ctx, json, (u32)strlen(json), r);
    if (g_verbose) printf("  %s %s ->%s %s\n", tool, json, r->is_error ? " ERROR" : "", r->text.data);
    return !r->is_error;
}

static bool walk_has(const ToolResult* r, const char* s) { return r->text.data && strstr(r->text.data, s); }

TEST(test_sec_walk_rules, "sec: deny / ask read rules hide entries from grep, glob and list of a parent folder") {
    char tmp[PATH_CAP], root[PATH_CAP];
    test_temp_path8("sec-walk", tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, root, PATH_CAP);
    walk_put(root, "secrets\\key.txt", "needle-secret\n");
    walk_put(root, "notes\\plan.txt", "needle-plain\n");
    walk_put(root, "notes\\private.env", "needle-env\n");

    PermRule rules[3];
    char err[128];
    CHECK(perm_rule_parse("deny read secrets/**", &rules[0], err, sizeof(err)));
    CHECK(perm_rule_parse("ask read **/*.env", &rules[1], err, sizeof(err)));
    CHECK(perm_rule_parse("deny grep notes/plan.txt", &rules[2], err, sizeof(err)));
    ToolCtx ctx = {};
    ctx.root = root;
    ToolResult r = {};

    // No rules: everything shows (the walks themselves work).
    CHECK(walk_run(&ctx, "grep", R"({"pattern":"needle","output_mode":"content"})", &r));
    CHECK(walk_has(&r, "needle-secret") && walk_has(&r, "needle-env"));

    ctx.rules = rules;
    ctx.rule_count = 2;
    CHECK(walk_run(&ctx, "grep", R"({"pattern":"needle","output_mode":"content"})", &r));
    CHECK(walk_has(&r, "needle-plain"));
    CHECK(!walk_has(&r, "needle-secret") && !walk_has(&r, "needle-env"));
    CHECK(walk_run(&ctx, "glob", R"({"pattern":"**/*"})", &r));
    CHECK(walk_has(&r, "plan.txt") && !walk_has(&r, "key.txt") && !walk_has(&r, "private.env"));
    CHECK(walk_run(&ctx, "list", R"({"depth":2})", &r));
    CHECK(walk_has(&r, "plan.txt") && !walk_has(&r, "key.txt") && !walk_has(&r, "private.env"));

    // A rule naming one tool hides only from that tool.
    ctx.rule_count = 3;
    CHECK(walk_run(&ctx, "grep", R"({"pattern":"needle"})", &r) && !walk_has(&r, "plan.txt"));
    CHECK(walk_run(&ctx, "glob", R"({"pattern":"**/*.txt"})", &r) && walk_has(&r, "plan.txt"));

    // The engine itself: allow rules and rules for other tools hide nothing.
    PermRule other[2];
    CHECK(perm_rule_parse("allow read secrets/**", &other[0], err, sizeof(err)));
    CHECK(perm_rule_parse("deny write secrets/**", &other[1], err, sizeof(err)));
    PermPolicy p = {};
    p.rules = other;
    p.rule_count = 2;
    p.root = root;
    char key[PATH_CAP];
    snprintf(key, PATH_CAP, "%s\\secrets\\key.txt", root);
    CHECK(!perm_walk_filters(&p, "grep") && !perm_walk_hides(&p, "grep", key));
    p.rules = rules;
    p.rule_count = 1;
    CHECK(perm_walk_filters(&p, "grep") && perm_walk_hides(&p, "grep", key));
    tool_result_free(&r);
}
