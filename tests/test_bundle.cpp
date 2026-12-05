// Bundled programs (cmake/bundle.cmake): the shell's PATH / environment with <bin> and <bin>\python, program
// detection for the prompt with a fake bin folder, and, when the build bundled them, the real embeddable Python's
// configuration (._pth + sitecustomize.py). Nothing is downloaded here.
#include "agent/fsutil.h"
#include "agent/gitbash.h"
#include "agent/glob.h"
#include "zc/proc.h"
#include "agent/tool.h"
#include "zc/str.h"
#include "project/env_info.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct BundleFx {
    char root[PATH_CAP];
    char bin[PATH_CAP];
    char bash[PATH_CAP];
    ToolCtx ctx;
    volatile bool cancel;
};
}  // namespace

static void put_file(const char* dir, const char* name, const char* text) {
    char path[PATH_CAP], err[256];
    snprintf(path, sizeof(path), "%s\\%s", dir, name);
    fs_write_atomic(path, text, (u32)strlen(text), err, sizeof(err));
}

// A project folder plus a bin folder (rg.exe, jq.exe; python\python.exe + python3.exe when `python`); the files are
// placeholders, only their names matter.
static BundleFx* bundle_fx(const char* name, bool python, bool bash) {
    BundleFx* f = (BundleFx*)calloc(1, sizeof(BundleFx));
    char tmp[PATH_CAP], err[256];
    test_temp_path8(name, tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, f->root, PATH_CAP);
    fs_mkdirs(f->root, err, sizeof(err));
    snprintf(f->bin, PATH_CAP, "%s\\fakebin", f->root);
    fs_mkdirs(f->bin, err, sizeof(err));
    put_file(f->bin, "rg.exe", "x");
    put_file(f->bin, "jq.exe", "x");
    if (python) {
        char py[PATH_CAP];
        snprintf(py, sizeof(py), "%s\\python", f->bin);
        fs_mkdirs(py, err, sizeof(err));
        put_file(py, "python.exe", "x");
        put_file(py, "python3.exe", "x");
    }
    f->ctx.root = f->root;
    f->ctx.bin_dir = f->bin;
    f->ctx.cancel = &f->cancel;
    if (bash && gitbash_find(f->bash, PATH_CAP)) f->ctx.bash_path = f->bash;
    return f;
}

static bool run_tool(BundleFx* f, const char* json, ToolResult* r) {
    tool_result_free(r);
    tool_run(tool_find("shell"), &f->ctx, json, (u32)strlen(json), r);
    if (g_verbose) printf("  shell %s ->%s %s\n", json, r->is_error ? " ERROR" : "", r->text.data);
    return !r->is_error;
}

static const char* text(const ToolResult* r) { return r->text.data ? r->text.data : ""; }

TEST(test_bundle_shell_env_cmd, "bundle: shell PATH has bin and bin\\python, Python variables (cmd.exe)") {
    BundleFx* f = bundle_fx("bundle-cmd", true, false);
    ToolResult r = {};
    char want[2 * PATH_CAP];
    snprintf(want, sizeof(want), "%s;%s\\python;", f->bin, f->bin);
    CHECK(run_tool(f, R"({"command":"echo [%PATH%]"})", &r));
    CHECKF(strstr(text(&r), want) && strstr(text(&r), "[") + 1 == strstr(text(&r), want), "PATH: %s", text(&r));
    CHECK(run_tool(f, R"({"command":"echo %PYTHONUTF8%-%PYTHONDONTWRITEBYTECODE%"})", &r) && strstr(text(&r), "1-1"));
    tool_result_free(&r);
    free(f);

    // Without a python folder only bin is added.
    f = bundle_fx("bundle-cmd-nopy", false, false);
    snprintf(want, sizeof(want), "[%s;", f->bin);
    CHECK(run_tool(f, R"({"command":"echo [%PATH%]"})", &r));
    CHECKF(strstr(text(&r), want) && !strstr(text(&r), "fakebin\\python"), "PATH: %s", text(&r));
    tool_result_free(&r);
    free(f);
}

TEST(test_bundle_shell_env_bash, "bundle: Git Bash finds python / python3 in bin\\python") {
    BundleFx* f = bundle_fx("bundle-bash", true, true);
    if (!f->ctx.bash_path) {
        if (g_verbose) printf("  (Git Bash not found: skipped)\n");
        free(f);
        return;
    }
    ToolResult r = {};
    CHECK(run_tool(f, R"({"command":"command -v python3; command -v python; echo \"$PYTHONUTF8$PYTHONDONTWRITEBYTECODE\""})", &r));
    CHECKF(strstr(text(&r), "fakebin/python/python3") && strstr(text(&r), "fakebin/python/python") && strstr(text(&r), "\n11"),
           "got %s", text(&r));
    // bin comes before bin\python, both ahead of the inherited PATH entries.
    CHECK(run_tool(f, R"({"command":"echo \"$PATH\" | tr ':' '\\n' | grep -n fakebin"})", &r));
    CHECKF(strstr(text(&r), "fakebin\n") && strstr(text(&r), "fakebin/python") && strstr(text(&r), "fakebin\n") < strstr(text(&r), "fakebin/python"),
           "got %s", text(&r));
    tool_result_free(&r);
    free(f);
}

TEST(test_bundle_env_programs, "bundle: env_programs tells bundled from installed programs") {
    BundleFx* f = bundle_fx("bundle-progs", true, false);
    char buf[512];
    env_programs(f->bin, buf, sizeof(buf));
    if (g_verbose) printf("  programs: %s\n", buf);
    const char* want = "bundled with the app: rg, jq, python (also python3; standard library only)";
    CHECKF(!strncmp(buf, want, strlen(want)), "got %s", buf);
    // fd isn't in the fake bin: it is installed (on PATH) or not found, never "bundled".
    const char* semi = strchr(buf, ';');
    const char* fd = strstr(buf, "fd");
    CHECKF(fd && (!semi || fd > semi), "got %s", buf);

    // No bin dir: nothing is bundled; every name is listed once.
    env_programs(nullptr, buf, sizeof(buf));
    CHECKF(!strstr(buf, "bundled"), "got %s", buf);
    static const char* const NAMES[] = { "rg", "fd", "jq", "python", "git", "node", "uv" };
    for (const char* n : NAMES) CHECKF(strstr(buf, n), "%s missing in %s", n, buf);
    char bash[PATH_CAP];
    if (gitbash_find(bash, sizeof(bash))) CHECKF(strstr(buf, "installed: ") && strstr(strstr(buf, "installed: "), "git"), "got %s", buf);

    // python without a python\ folder isn't bundled even if a python.exe sits in bin itself.
    BundleFx* g = bundle_fx("bundle-progs-nopy", false, false);
    put_file(g->bin, "python.exe", "x");
    env_programs(g->bin, buf, sizeof(buf));
    CHECKF(!strncmp(buf, "bundled with the app: rg, jq;", 29) || !strcmp(buf, "bundled with the app: rg, jq"), "got %s", buf);
    free(g);
    free(f);
}

// The real bundled interpreter next to the test exe (build\<preset>\bin\python), when this build has one.
static bool bundled_python(char* out, u32 cap) {
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    char dir[PATH_CAP];
    utf8_from_wide_trunc(dir, sizeof(dir), exe);
    char* slash = strrchr(dir, '\\');
    if (!slash) return false;
    *slash = 0;
    snprintf(out, cap, "%s\\bin\\python\\python3.exe", dir);
    return path_is_file(out);
}

static bool run_py(const char* py, const char* cwd, const char* a1, const char* a2, Vec<char>* out, i32* code) {
    Vec<char> cmd = {};
    cmdline_arg(&cmd, py);
    cmdline_arg(&cmd, a1);
    if (a2) cmdline_arg(&cmd, a2);
    vec_push(&cmd, '\0');
    static const char* const ENV[] = { "PYTHONUTF8=1", "PYTHONDONTWRITEBYTECODE=1", "PYTHONPATH=C:\\nonexistent-ade-test" };
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.cwd = cwd;
    o.env = ENV;
    o.env_count = ARRAY_COUNT(ENV);
    Proc p = {};
    char err[256];
    bool ok = proc_spawn(&p, &o, err, sizeof(err)) && proc_wait(&p, 20000, code);
    proc_wait_output(&p, 2000);
    proc_take(&p, out);
    vec_push(out, '\0');
    proc_close(&p);
    vec_free(&cmd);
    return ok;
}

TEST(test_bundle_python, "bundle: embeddable Python is isolated, imports next to the script, has exit()") {
    char py[PATH_CAP];
    if (!bundled_python(py, sizeof(py))) {
        if (g_verbose) printf("  (no bundled python in this build: skipped)\n");
        return;
    }
    BundleFx* f = bundle_fx("bundle-python", false, false);
    char scripts[PATH_CAP], err[256], main_py[PATH_CAP];
    snprintf(scripts, sizeof(scripts), "%s\\scripts", f->root);
    fs_mkdirs(scripts, err, sizeof(err));
    put_file(scripts, "helper_mod.py", "X = 42\n");
    put_file(scripts, "main.py",
             "import sys, helper_mod\n"
             "print('helper', helper_mod.X)\n"
             "print('utf8', sys.flags.utf8_mode, 'isolated', sys.flags.isolated, 'dwb', int(sys.dont_write_bytecode))\n"
             "print('nopath', not any('nonexistent-ade-test' in p for p in sys.path))\n"
             "print('nosite', not any('site-packages' in p for p in sys.path))\n"
             "import json, sqlite3, zipfile, urllib.request, csv, pathlib\n"
             "print('stdlib ok')\n"
             "exit(3)\n");
    snprintf(main_py, sizeof(main_py), "%s\\main.py", scripts);
    Vec<char> out = {};
    i32 code = -1;
    CHECK(run_py(py, f->root, main_py, nullptr, &out, &code));
    const char* s = out.data ? out.data : "";
    if (g_verbose) printf("  %s\n", s);
    CHECKF(code == 3, "exit code %d: %s", code, s);
    CHECKF(strstr(s, "helper 42") && strstr(s, "utf8 1 isolated 1 dwb 1") && strstr(s, "nopath True") && strstr(s, "nosite True") &&
               strstr(s, "stdlib ok"),
           "got %s", s);
    // -c gets the current folder as sys.path[0], like a normal python.
    out.count = 0;
    CHECK(run_py(py, scripts, "-c", "import helper_mod, sys; print(helper_mod.X, repr(sys.path[0]))", &out, &code));
    CHECKF(code == 0 && out.data && strstr(out.data, "42 ''"), "got %s", out.data);
    // -I keeps the safe path: no import from the current folder.
    out.count = 0;
    CHECK(run_py(py, scripts, "-I", "-cimport helper_mod", &out, &code) && code != 0);
    vec_free(&out);
    free(f);
}
