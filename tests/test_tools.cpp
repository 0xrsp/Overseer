// Agent tools (agent/tool.h): registry, read, write, edit, multi_edit, glob, list, grep, todo_write. Temp dirs only.
#include "agent/checkpoint.h"
#include "agent/fsutil.h"
#include "agent/perm.h"
#include "agent/tool.h"
#include "zc/str.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct Fixture {
    char root[PATH_CAP];
    ToolCtx ctx;
    TodoList todos;
};
}  // namespace

static Fixture* fx_new(const char* name) {
    Fixture* f = (Fixture*)calloc(1, sizeof(Fixture));
    char tmp[PATH_CAP], err[256];
    test_temp_path8(name, tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, f->root, PATH_CAP);
    fs_mkdirs(f->root, err, sizeof(err));
    f->ctx.root = f->root;
    f->ctx.todos = &f->todos;
    return f;
}

static void fx_path(Fixture* f, const char* rel, char* out) {
    path_resolve(f->root, rel, out, PATH_CAP);
}

static void fx_put(Fixture* f, const char* rel, const char* data, u32 len = 0xFFFFFFFFu) {
    char p[PATH_CAP], err[256];
    fx_path(f, rel, p);
    if (len == 0xFFFFFFFFu) len = (u32)strlen(data);
    CHECKF(fs_write_atomic(p, data, len, err, sizeof(err)), "put %s: %s", rel, err);
}

static bool fx_is(Fixture* f, const char* rel, const char* data, u32 len = 0xFFFFFFFFu) {
    char p[PATH_CAP];
    fx_path(f, rel, p);
    if (len == 0xFFFFFFFFu) len = (u32)strlen(data);
    u32 got = 0;
    char* d = test_read_file(p, &got);
    const bool ok = d && got == len && !memcmp(d, data, len);
    free(d);
    return ok;
}

static bool call(Fixture* f, const char* tool, const char* json, ToolResult* r) {
    tool_result_free(r);
    const ToolDef* d = tool_find(tool);
    CHECKF(d != nullptr, "tool %s not registered", tool);
    if (!d) return false;
    tool_run(d, &f->ctx, json, (u32)strlen(json), r);
    if (g_verbose) printf("  %s %s ->%s %s\n", tool, json, r->is_error ? " ERROR" : "", r->text.data);
    return !r->is_error;
}

static bool has(const ToolResult* r, const char* s) { return r->text.data && strstr(r->text.data, s); }

TEST(test_tools_registry, "agent: tool registry and specs") {
    static const char* const names[] = { "edit", "glob", "grep", "list", "multi_edit", "read", "shell", "shell_kill",
                                         "shell_output", "todo_write", "write" };
    for (const char* n : names) CHECKF(tool_find(n) != nullptr, "missing tool %s", n);
    CHECK(tool_find("nope") == nullptr);
    ToolSpec specs[64];
    const u32 n = tools_specs(specs, 64, 0);
    CHECK(n == tool_count() && n >= ARRAY_COUNT(names));
    for (u32 i = 0; i < n; ++i) {
        if (i) CHECKF(strcmp(specs[i - 1].name, specs[i].name) < 0, "specs not sorted at %s", specs[i].name);
        JsonDoc d = {};
        const bool ok = json_parse(&d, specs[i].schema_json, (u32)strlen(specs[i].schema_json));
        CHECKF(ok && json_kind(&d, 0) == JSON_OBJECT, "schema of %s: %s", specs[i].name, d.err);
        CHECKF(json_get(&d, 0, "properties") != JSON_NONE, "schema of %s has no properties", specs[i].name);
        json_free(&d);
        CHECK(strlen(specs[i].description) > 40);
    }
    const u32 ro = tools_specs(specs, 64, TOOL_WRITES | TOOL_EXEC | TOOL_NETWORK);
    CHECK(ro < n && ro >= 5);
}

TEST(test_tools_args, "agent: tool argument errors") {
    Fixture* f = fx_new("targs");
    ToolResult r = {};
    CHECK(!call(f, "read", "{not json", &r) && has(&r, "Invalid arguments JSON"));
    CHECK(!call(f, "read", "[1,2]", &r) && has(&r, "JSON object"));
    CHECK(!call(f, "read", "{}", &r) && has(&r, "path"));
    CHECK(!call(f, "read", R"({"path":"a*b"})", &r) && has(&r, "Invalid path"));
    CHECK(!call(f, "read", R"({"path":"../outside.txt"})", &r) && has(&r, "outside the project"));
    CHECK(!call(f, "read", R"({"path":"x.txt","offset":-3})", &r));
    CHECK(!call(f, "edit", R"({"path":"x.txt","old_string":5,"new_string":"a"})", &r));
    tool_result_free(&r);
    free(f);
}

TEST(test_tools_read, "agent: read tool") {
    Fixture* f = fx_new("tread");
    ToolResult r = {};
    fx_put(f, "a.txt", "alpha\nbeta\ngamma\n");
    CHECK(call(f, "read", R"({"path":"a.txt"})", &r));
    CHECK(r.text.data && !strcmp(r.text.data, "1\talpha\n2\tbeta\n3\tgamma\n"));
    CHECK(call(f, "read", R"({"file_path":"a.txt","offset":2,"limit":1})", &r));
    CHECK(r.text.data && !strncmp(r.text.data, "2\tbeta\n", 7) && !has(&r, "alpha") && has(&r, "Showing lines 2-2 of 3"));
    CHECK(call(f, "read", R"({"path":"a.txt","offset":"3"})", &r) && r.text.data && !strncmp(r.text.data, "3\tgamma", 7));
    CHECK(call(f, "read", R"({"path":"a.txt","offset":9})", &r) && has(&r, "has only 3 lines"));

    fx_put(f, "bom.txt", "\xEF\xBB\xBFhello\r\nworld");
    CHECK(call(f, "read", R"({"path":"bom.txt"})", &r) && r.text.data && !strcmp(r.text.data, "1\thello\n2\tworld\n"));
    fx_put(f, "u16.txt", "\xFF\xFEh\0i\0\n\0", 8);
    CHECK(call(f, "read", R"({"path":"u16.txt"})", &r) && r.text.data && !strcmp(r.text.data, "1\thi\n"));
    fx_put(f, "empty.txt", "");
    CHECK(call(f, "read", R"({"path":"empty.txt"})", &r) && has(&r, "is empty"));
    fx_put(f, "bin.dat", "MZ\x90\0\x03\0\0\0\x04\0\0\0", 12);
    CHECK(!call(f, "read", R"({"path":"bin.dat"})", &r) && has(&r, "binary"));
    CHECK(!call(f, "read", R"({"path":"missing.txt"})", &r) && has(&r, "not found"));
    CHECK(!call(f, "read", R"({"path":"."})", &r) && has(&r, "directory"));

    fx_put(f, "img.png", "\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
    CHECK(call(f, "read", R"({"path":"img.png"})", &r) && r.image_b64.count > 0 && !strcmp(r.image_mime, "image/png"));
    CHECK(!strncmp(r.image_b64.data, "iVBORw0KGgo", 11));
    fx_put(f, "doc.pdf", "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");
    CHECK(call(f, "read", R"({"path":"doc.pdf"})", &r) && !strcmp(r.image_mime, "application/pdf"));

    // Many lines: default limit, total count.
    Vec<char> big = {};
    for (u32 i = 1; i <= 30000; ++i) buf_printf(&big, "line %u\n", i);
    fx_put(f, "big.txt", big.data, big.count);
    CHECK(call(f, "read", R"({"path":"big.txt"})", &r));
    CHECK(has(&r, "\n2000\tline 2000\n") && !has(&r, "line 2001\n") && has(&r, "Showing lines 1-2000 of 30000"));
    CHECK(call(f, "read", R"({"path":"big.txt","offset":29999})", &r) && has(&r, "\n30000\tline 30000") && has(&r, "29999-30000 of 30000"));
    // Output byte cap.
    big.count = 0;
    for (u32 i = 0; i < 3000; ++i) {
        for (u32 k = 0; k < 199; ++k) buf_append(&big, "y", 1);
        buf_append(&big, "\n", 1);
    }
    fx_put(f, "wide.txt", big.data, big.count);
    CHECK(call(f, "read", R"({"path":"wide.txt","limit":3000})", &r) && has(&r, "output size limit") && r.text.count < 270 * 1024);
    // Long lines, including one longer than the read buffer.
    big.count = 0;
    for (u32 i = 0; i < 5000; ++i) buf_append(&big, "x", 1);
    buf_append(&big, "\n", 1);
    for (u32 i = 0; i < 100000; ++i) buf_append(&big, "z", 1);
    buf_append(&big, "\nnext\n", 6);
    fx_put(f, "long.txt", big.data, big.count);
    CHECK(call(f, "read", R"({"path":"long.txt"})", &r));
    CHECK(has(&r, "[line truncated, 5000 chars total]") && has(&r, "[line truncated, 100000 chars total]") && has(&r, "\n3\tnext\n"));
    vec_free(&big);
    tool_result_free(&r);
    free(f);
}

TEST(test_tools_write, "agent: write tool") {
    Fixture* f = fx_new("twrite");
    ToolResult r = {};
    char cpdir[PATH_CAP], err[256];
    test_temp_path8("twrite-cp", cpdir, sizeof(cpdir));
    Checkpoints cp;
    CHECK(cp_open(&cp, cpdir, err, sizeof(err)));
    cp_begin_turn(&cp, 1);
    f->ctx.cp = &cp;

    CHECK(call(f, "write", R"({"path":"new/dir/f.txt","content":"one\ntwo\n"})", &r) && has(&r, "Created"));
    CHECK(fx_is(f, "new/dir/f.txt", "one\ntwo\n"));
    char p[PATH_CAP];
    fx_path(f, "new/dir/f.txt", p);
    CHECK(r.changed_count == 1 && !strcmp(r.changed.data, p));
    CHECK(cp.entries.count == 1 && !cp.entries.data[0].existed);

    fx_put(f, "crlf.txt", "a\r\nb\r\n");
    CHECK(call(f, "write", R"({"path":"crlf.txt","content":"x\ny\n"})", &r) && has(&r, "CRLF"));
    CHECK(fx_is(f, "crlf.txt", "x\r\ny\r\n"));
    fx_put(f, "bom.txt", "\xEF\xBB\xBFold\n");
    CHECK(call(f, "write", R"({"path":"bom.txt","content":"new\n"})", &r));
    CHECK(fx_is(f, "bom.txt", "\xEF\xBB\xBFnew\n"));
    fx_put(f, "u16.txt", "\xFF\xFEo\0", 4);
    CHECK(call(f, "write", R"({"path":"u16.txt","content":"hé"})", &r));
    CHECK(fx_is(f, "u16.txt", "\xFF\xFEh\0\xE9\0", 6));
    CHECK(cp.entries.count == 4);

    // Outside the root: refused, nothing written.
    char outside[PATH_CAP];
    test_temp_path8("twrite-outside\\x.txt", outside, sizeof(outside));
    Vec<char> json = {};
    JsonWriter w;
    jw_init(&w, &json);
    jw_obj_begin(&w);
    jw_key(&w, "path");
    jw_str(&w, outside);
    jw_key(&w, "content");
    jw_str(&w, "nope");
    jw_obj_end(&w);
    CHECK(!call(f, "write", json.data, &r) && has(&r, "outside"));
    FsStat st;
    CHECK(!fs_stat(outside, &st));
    CHECK(!call(f, "write", R"({"path":"new"})", &r) && has(&r, "content"));
    CHECK(!call(f, "write", R"({"path":"new","content":"x"})", &r) && has(&r, "directory"));
    vec_free(&json);
    cp_close(&cp);
    tool_result_free(&r);
    free(f);
}

TEST(test_tools_edit, "agent: edit and multi_edit tools") {
    Fixture* f = fx_new("tedit");
    ToolResult r = {};
    const char* src = "int a = 1;\nint b = 2;\n";
    fx_put(f, "x.c", src);
    CHECK(call(f, "edit", R"({"path":"x.c","old_string":"a = 1","new_string":"a = 10"})", &r) && has(&r, "1 replacement at line 1"));
    CHECK(fx_is(f, "x.c", "int a = 10;\nint b = 2;\n"));
    CHECK(r.changed_count == 1);
    CHECK(!call(f, "edit", R"({"path":"x.c","old_string":"zzz","new_string":"y"})", &r) && has(&r, "not found"));
    CHECK(!call(f, "edit", R"({"path":"x.c","old_string":"int","new_string":"long"})", &r) && has(&r, "matches 2 times"));
    CHECK(!call(f, "edit", R"({"path":"x.c","old_string":"int","new_string":"int"})", &r) && has(&r, "identical"));
    CHECK(!call(f, "edit", R"({"path":"x.c","old_string":"","new_string":"x"})", &r) && has(&r, "empty"));
    CHECK(fx_is(f, "x.c", "int a = 10;\nint b = 2;\n"));
    CHECK(call(f, "edit", R"({"path":"x.c","old_string":"int","new_string":"long","replace_all":true})", &r) && has(&r, "2 replacements"));
    CHECK(fx_is(f, "x.c", "long a = 10;\nlong b = 2;\n"));
    CHECK(!call(f, "edit", R"({"path":"nofile.c","old_string":"a","new_string":"b"})", &r) && has(&r, "not found"));

    // CRLF file, LF strings spanning lines.
    fx_put(f, "w.txt", "one\r\ntwo\r\nthree\r\n");
    CHECK(call(f, "edit", R"({"path":"w.txt","old_string":"one\ntwo","new_string":"1\n2\n2b"})", &r));
    CHECK(fx_is(f, "w.txt", "1\r\n2\r\n2b\r\nthree\r\n"));
    // Mixed line endings: the CRLF form of the strings is tried.
    fx_put(f, "m.txt", "a\r\nb\nc\r\n");
    CHECK(call(f, "edit", R"({"path":"m.txt","old_string":"a\nb","new_string":"A\nB"})", &r));
    CHECK(fx_is(f, "m.txt", "A\r\nB\nc\r\n"));
    fx_put(f, "bom.txt", "\xEF\xBB\xBFhello\n");
    CHECK(call(f, "edit", R"({"path":"bom.txt","old_string":"hello","new_string":"bye"})", &r));
    CHECK(fx_is(f, "bom.txt", "\xEF\xBB\xBF" "bye\n"));
    fx_put(f, "bin.dat", "a\0b", 3);
    CHECK(!call(f, "edit", R"({"path":"bin.dat","old_string":"a","new_string":"b"})", &r) && has(&r, "binary"));

    fx_put(f, "y.c", src);
    CHECK(call(f, "multi_edit", R"({"path":"y.c","edits":[{"old_string":"a = 1","new_string":"a = 5"},{"old_string":"b = 2","new_string":"b = 6"},{"old_string":"a = 5","new_string":"a = 7"}]})", &r));
    CHECK(fx_is(f, "y.c", "int a = 7;\nint b = 6;\n") && has(&r, "3 edits"));
    CHECK(!call(f, "multi_edit", R"({"path":"y.c","edits":[{"old_string":"a = 7","new_string":"a = 8"},{"old_string":"missing","new_string":"x"}]})", &r));
    CHECK(has(&r, "Edit #2") && has(&r, "No changes"));
    CHECK(fx_is(f, "y.c", "int a = 7;\nint b = 6;\n"));
    CHECK(!call(f, "multi_edit", R"({"path":"y.c","edits":[]})", &r));
    CHECK(!call(f, "multi_edit", R"({"path":"y.c","edits":[5]})", &r) && has(&r, "Edit #1"));
    tool_result_free(&r);
    free(f);
}

static void set_mtime(Fixture* f, const char* rel, u64 t) {
    char p[PATH_CAP];
    wchar_t w[PATH_CAP + 16];
    fx_path(f, rel, p);
    fs_wide(p, w, ARRAY_COUNT(w));
    HANDLE h = CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    FILETIME ft = { (DWORD)t, (DWORD)(t >> 32) };
    CHECK(h != INVALID_HANDLE_VALUE && SetFileTime(h, nullptr, nullptr, &ft));
    CloseHandle(h);
}

TEST(test_tools_glob_list, "agent: glob and list tools") {
    Fixture* f = fx_new("tglob");
    ToolResult r = {};
    fx_put(f, "a.ts", "a");
    fx_put(f, "src/b.ts", "b");
    fx_put(f, "src/deep/c.ts", "c");
    fx_put(f, "src/d.js", "d");
    fx_put(f, "node_modules/pkg/x.ts", "x");
    fx_put(f, ".git/y.ts", "y");
    const u64 base = 133000000000000000ull;
    set_mtime(f, "a.ts", base);
    set_mtime(f, "src/b.ts", base + 10000000);
    set_mtime(f, "src/deep/c.ts", base + 20000000);
    CHECK(call(f, "glob", R"({"pattern":"**/*.ts"})", &r));
    CHECKF(r.text.data && !strcmp(r.text.data, "src/deep/c.ts\nsrc/b.ts\na.ts\n"), "got %s", r.text.data);
    CHECK(call(f, "glob", R"({"pattern":"*.ts"})", &r) && !strcmp(r.text.data, "a.ts\n"));
    CHECK(call(f, "glob", R"({"pattern":"node_modules/**/*.ts"})", &r) && has(&r, "node_modules/pkg/x.ts"));
    CHECK(call(f, "glob", R"({"pattern":"src/**/*.{ts,js}"})", &r) && has(&r, "src/d.js") && has(&r, "src/deep/c.ts") && !has(&r, "a.ts\n"));
    CHECK(call(f, "glob", R"({"pattern":"*.ts","path":"src"})", &r) && !strcmp(r.text.data, "src/b.ts\n"));
    CHECK(call(f, "glob", R"({"pattern":"**/*.rs"})", &r) && has(&r, "No files found"));
    CHECK(call(f, "glob", R"({"pattern":"src/d.js"})", &r) && has(&r, "src/d.js"));
    CHECK(call(f, "glob", R"({"pattern":"**/*.TS"})", &r) && has(&r, "src/b.ts"));

    CHECK(call(f, "list", R"({})", &r) && has(&r, "  src/\n") && has(&r, "  a.ts  (1 B)\n") && !has(&r, "deep/"));
    CHECK(call(f, "list", R"({"depth":2})", &r) && has(&r, "    deep/\n") && has(&r, "    b.ts") && !has(&r, "x.ts") && !has(&r, "y.ts"));
    CHECK(call(f, "list", R"({"ignore":["*.ts"]})", &r) && !has(&r, "a.ts") && has(&r, "src/"));
    CHECK(call(f, "list", R"({"path":"src/deep"})", &r) && has(&r, "c.ts"));
    CHECK(!call(f, "list", R"({"path":"a.ts"})", &r) && has(&r, "is a file"));
    CHECK(!call(f, "list", R"({"depth":5})", &r));
    tool_result_free(&r);
    free(f);
}

static void grep_cases(Fixture* f, bool rg) {
    ToolResult r = {};
    const char* tag = rg ? "rg" : "builtin";
    CHECKF(call(f, "grep", R"({"pattern":"needle"})", &r) && has(&r, "src/a.c") && has(&r, "docs/x.md") && !has(&r, "b.h"), "%s files", tag);
    CHECKF(call(f, "grep", R"({"pattern":"needle","case_insensitive":true})", &r) && has(&r, "src/b.h"), "%s -i", tag);
    CHECKF(call(f, "grep", R"({"pattern":"needle","-i":true,"output_mode":"count"})", &r) && has(&r, "docs/x.md:1") && has(&r, "src/b.h:1"), "%s count", tag);
    CHECKF(call(f, "grep", R"({"pattern":"needle","output_mode":"content"})", &r) &&
               has(&r, "src/a.c\n2:  return 0; // needle\n") && has(&r, "docs/x.md\n2:needle in docs\n") &&
               has(&r, "\n\n") && !has(&r, "src/a.c:2:"), "%s content", tag);
    CHECKF(call(f, "grep", R"({"pattern":"return","output_mode":"content","context":1})", &r) &&
               has(&r, "src/a.c\n1-int main() {\n2:  return 0; // needle\n3-}\n") && !has(&r, "src/a.c-1-"), "%s context", tag);
    CHECKF(call(f, "grep", R"({"pattern":"needle","glob":"*.c"})", &r) && has(&r, "src/a.c") && !has(&r, "docs"), "%s glob", tag);
    CHECKF(call(f, "grep", R"({"pattern":"needle","type":"md"})", &r) && has(&r, "docs/x.md") && !has(&r, "src/a.c"), "%s type", tag);
    CHECKF(call(f, "grep", R"({"pattern":"needle","path":"docs"})", &r) && has(&r, "docs/x.md") && !has(&r, "src/"), "%s path", tag);
    CHECKF(call(f, "grep", R"({"pattern":"needle","path":"src/a.c","output_mode":"content"})", &r) &&
               has(&r, "src/a.c\n2:  return 0; // needle\n"), "%s file path", tag);
    CHECKF(call(f, "grep", R"({"pattern":"^line (0|5)$","path":"docs/lines.txt","output_mode":"content"})", &r) &&
               r.text.data && !strcmp(r.text.data, "docs/lines.txt\n1:line 0\n6:line 5\n"), "%s multi-match grouped", tag);
    CHECKF(call(f, "grep", R"({"pattern":"^line (1|6)$","path":"docs/lines.txt","output_mode":"content","context":1})", &r) &&
               r.text.data && !strcmp(r.text.data, "docs/lines.txt\n1-line 0\n2:line 1\n3-line 2\n--\n6-line 5\n7:line 6\n8-line 7\n"),
               "%s multi-hunk context", tag);
    CHECKF(call(f, "grep", R"({"pattern":"(int|define) [A-Z]+","output_mode":"content"})", &r) && has(&r, "NEEDLE 1"), "%s regex", tag);
    CHECKF(call(f, "grep", R"({"pattern":"zzzqqq"})", &r) && has(&r, "No matches"), "%s none", tag);
    call(f, "grep", R"({"pattern":"line","output_mode":"content","head_limit":3})", &r);
    CHECKF(has(&r, "more lines not shown") || has(&r, "output limit"), "%s head_limit", tag);
    CHECKF(!call(f, "grep", R"({"pattern":"("})", &r), "%s bad regex", tag);
    tool_result_free(&r);
}

TEST(test_tools_grep, "agent: grep tool (ripgrep and built-in)") {
    Fixture* f = fx_new("tgrep");
    fx_put(f, "src/a.c", "int main() {\n  return 0; // needle\n}\n");
    fx_put(f, "src/b.h", "#define NEEDLE 1\n");
    fx_put(f, "docs/x.md", "no match here\nneedle in docs\n");
    Vec<char> lines = {};
    for (u32 i = 0; i < 20; ++i) buf_printf(&lines, "line %u\n", i);
    fx_put(f, "docs/lines.txt", lines.data, lines.count);
    vec_free(&lines);

    char rg[PATH_CAP];
    if (proc_find_exe("rg.exe", nullptr, rg, PATH_CAP)) grep_cases(f, true);
    else if (g_verbose) printf("  (rg not found: ripgrep cases skipped)\n");

    // Built-in search: hide rg by emptying PATH for the duration.
    static wchar_t saved[32767];
    const DWORD n = GetEnvironmentVariableW(L"PATH", saved, ARRAY_COUNT(saved));
    SetEnvironmentVariableW(L"PATH", L"");
    CHECK(!proc_find_exe("rg.exe", nullptr, rg, PATH_CAP));
    grep_cases(f, false);
    if (n && n < ARRAY_COUNT(saved)) SetEnvironmentVariableW(L"PATH", saved);
    free(f);
}

static void json_obj2(Vec<char>* out, const char* k1, const char* v1, const char* k2, const char* v2) {
    out->count = 0;
    JsonWriter w;
    jw_init(&w, out);
    jw_obj_begin(&w);
    jw_key(&w, k1);
    jw_str(&w, v1);
    if (k2) {
        jw_key(&w, k2);
        jw_str(&w, v2);
    }
    jw_obj_end(&w);
}

TEST(test_tools_paths, "agent: long paths, approved outside paths, permission requests") {
    Fixture* f = fx_new("tlong");
    ToolResult r = {};
    Vec<char> json = {};
    char rel[700] = "deep";
    for (u32 i = 0; i < 30; ++i) str_append(rel, sizeof(rel), "/abcdefghij");
    str_append(rel, sizeof(rel), "/f.txt");
    json_obj2(&json, "path", rel, "content", "long path content\n");
    CHECK(call(f, "write", json.data, &r));
    json_obj2(&json, "path", rel, nullptr, nullptr);
    CHECK(call(f, "read", json.data, &r) && has(&r, "long path content"));
    CHECK(call(f, "glob", R"({"pattern":"deep/**/f.txt"})", &r) && has(&r, "abcdefghij/f.txt"));

    // Outside the roots: refused unless the call was approved.
    char outside[PATH_CAP], err[256];
    test_temp_path8("tlong-outside.txt", outside, sizeof(outside));
    fs_write_atomic(outside, "out\n", 4, err, sizeof(err));
    json_obj2(&json, "path", outside, nullptr, nullptr);
    CHECK(!call(f, "read", json.data, &r) && has(&r, "outside"));
    f->ctx.allow_outside = true;
    CHECK(call(f, "read", json.data, &r) && r.text.data && !strcmp(r.text.data, "1\tout\n"));
    f->ctx.allow_outside = false;
    // Extra roots.
    char extra[PATH_CAP];
    path_resolve(nullptr, outside, extra, PATH_CAP);
    *strrchr(extra, '\\') = 0;
    const char* extras[] = { extra };
    f->ctx.extra_roots = extras;
    f->ctx.extra_root_count = 1;
    CHECK(call(f, "read", json.data, &r));
    f->ctx.extra_roots = nullptr;
    f->ctx.extra_root_count = 0;

    struct Row { const char* tool; const char* args; const char* path; const char* command; };
    static const Row rows[] = {
        { "shell", R"({"command":"ls -la","cwd":"src"})", "src", "ls -la" },
        { "shell", R"({"command":"ls"})", nullptr, "ls" },
        { "read", R"({"file_path":"a.c"})", "a.c", nullptr },
        { "glob", R"({"pattern":"**/*"})", ".", nullptr },
        { "todo_write", R"({"todos":[]})", nullptr, nullptr },
    };
    for (const Row& row : rows) {
        JsonDoc d = {};
        CHECK(json_parse(&d, row.args, (u32)strlen(row.args)));
        PermRequest q;
        const ToolDef* def = tool_find(row.tool);
        tool_perm_request(def, &d, 0, &q);
        CHECKF(q.tool == def->name && q.flags == def->flags, "%s", row.tool);
        CHECKF(row.path ? q.path && !strcmp(q.path, row.path) : !q.path, "%s path %s", row.tool, q.path ? q.path : "(null)");
        CHECKF(row.command ? q.command && !strcmp(q.command, row.command) : !q.command, "%s command", row.tool);
        json_free(&d);
    }
    vec_free(&json);
    tool_result_free(&r);
    free(f);
}

TEST(test_tools_todo, "agent: todo_write tool") {
    Fixture* f = fx_new("ttodo");
    ToolResult r = {};
    CHECK(call(f, "todo_write", R"({"todos":[{"content":"Read code","status":"completed"},{"content":"Fix\nbug","status":"in_progress"},{"content":"Test","status":"pending"}]})", &r));
    CHECK(f->todos.count == 3 && f->todos.version == 1 && f->todos.items[1].status == TODO_IN_PROGRESS);
    CHECK(!strcmp(f->todos.items[1].content, "Fix bug"));
    CHECK(has(&r, "1 pending, 1 in progress, 1 completed"));
    CHECK(!call(f, "todo_write", R"({"todos":[{"content":"x","status":"done"}]})", &r) && has(&r, "status"));
    CHECK(!call(f, "todo_write", R"({"todos":"x"})", &r));
    CHECK(f->todos.count == 3 && f->todos.version == 1);
    CHECK(call(f, "todo_write", R"({"todos":[]})", &r) && f->todos.count == 0 && f->todos.version == 2);
    tool_result_free(&r);
    free(f);
}
