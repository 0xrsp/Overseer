// shell / shell_output / shell_kill tools. Git Bash cases are skipped when it isn't installed; the cmd.exe fallback
// always runs.
#include "agent/fsutil.h"
#include "agent/gitbash.h"
#include "agent/tool.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
struct ShellFx {
    char root[PATH_CAP];
    char bash[PATH_CAP];
    char bin[PATH_CAP];
    ToolCtx ctx;
    BgJobs jobs;
    volatile bool cancel;
};
}  // namespace

static ShellFx* shell_fx(const char* name, bool bash) {
    ShellFx* f = (ShellFx*)calloc(1, sizeof(ShellFx));
    char tmp[PATH_CAP], err[256];
    test_temp_path8(name, tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, f->root, PATH_CAP);
    fs_mkdirs(f->root, err, sizeof(err));
    snprintf(f->bin, PATH_CAP, "%s\\bindirmarker", f->root);
    fs_mkdirs(f->bin, err, sizeof(err));
    f->ctx.root = f->root;
    f->ctx.bin_dir = f->bin;
    f->ctx.jobs = &f->jobs;
    f->ctx.cancel = &f->cancel;
    if (bash && gitbash_find(f->bash, PATH_CAP)) f->ctx.bash_path = f->bash;
    return f;
}

static bool sh(ShellFx* f, const char* tool, const char* json, ToolResult* r) {
    tool_result_free(r);
    tool_run(tool_find(tool), &f->ctx, json, (u32)strlen(json), r);
    if (g_verbose) printf("  %s %s ->%s %s\n", tool, json, r->is_error ? " ERROR" : "", r->text.data);
    return !r->is_error;
}

static bool has(const ToolResult* r, const char* s) { return r->text.data && strstr(r->text.data, s); }

static DWORD WINAPI cancel_later(void* arg) {
    Sleep(500);
    *(volatile bool*)arg = true;
    return 0;
}

TEST(test_tools_shell_cmd, "agent: shell tool (cmd.exe fallback)") {
    ShellFx* f = shell_fx("tshell-cmd", false);
    ToolResult r = {};
    CHECK(sh(f, "shell", R"({"command":"echo hi there"})", &r) && has(&r, "hi there") && has(&r, "cmd.exe"));
    CHECK(!sh(f, "shell", R"({"command":"exit 4"})", &r) && has(&r, "Exit code: 4"));
    CHECK(!sh(f, "shell", R"({})", &r) && has(&r, "command"));
    tool_result_free(&r);
    free(f);
}

TEST(test_tools_shell_bash, "agent: shell tool (Git Bash)") {
    ShellFx* f = shell_fx("tshell-bash", true);
    if (!f->ctx.bash_path) {
        if (g_verbose) printf("  (Git Bash not found: skipped)\n");
        free(f);
        return;
    }
    ToolResult r = {};
    CHECK(sh(f, "shell", R"({"command":"echo hello"})", &r) && r.text.data && !strcmp(r.text.data, "hello"));
    CHECK(!sh(f, "shell", R"({"command":"echo before; exit 3"})", &r) && has(&r, "before") && has(&r, "Exit code: 3"));
    // Quotes, $, backslashes and non-ASCII reach bash unchanged.
    CHECK(sh(f, "shell", R"({"command":"echo \"a  b\" 'c$d' \\\\x && printf '%s\\n' \"$((1+2))\" && echo h\u00e9llo"})", &r));
    CHECKF(has(&r, "a  b c$d \\x\n3\nh\xC3\xA9llo"), "got %s", r.text.data);
    CHECK(sh(f, "shell", R"({"command":"echo out; echo err >&2"})", &r) && has(&r, "out") && has(&r, "err"));
    // Progress-bar style carriage returns and ANSI colors are cleaned.
    CHECK(sh(f, "shell", R"({"command":"printf '10%%\\r50%%\\rdone\\n\\033[31mred\\033[0m\\n'"})", &r));
    CHECKF(r.text.data && !strcmp(r.text.data, "done\nred"), "got %s", r.text.data);
    // cwd and the bundled bin dir on PATH.
    char err[256], sub[PATH_CAP];
    snprintf(sub, PATH_CAP, "%s\\sub dir", f->root);
    fs_mkdirs(sub, err, sizeof(err));
    CHECK(sh(f, "shell", R"({"command":"pwd","cwd":"sub dir"})", &r) && has(&r, "/sub dir"));
    CHECK(sh(f, "shell", R"({"command":"echo $PATH"})", &r) && has(&r, "bindirmarker"));
    CHECK(!sh(f, "shell", R"({"command":"pwd","cwd":"../.."})", &r) && has(&r, "outside"));

    // Timeout kills the tree.
    f64 t0 = timer_now();
    CHECK(!sh(f, "shell", R"({"command":"sleep 30 & sleep 30","timeout":1500})", &r) && has(&r, "timed out"));
    CHECK(timer_now() - t0 < 10.0);
    // Cancel.
    f->cancel = false;
    HANDLE th = CreateThread(nullptr, 0, cancel_later, (void*)&f->cancel, 0, nullptr);
    t0 = timer_now();
    CHECK(!sh(f, "shell", R"({"command":"sleep 30"})", &r) && has(&r, "Cancelled"));
    CHECK(timer_now() - t0 < 10.0);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    f->cancel = false;
    // Output cap: head + tail with a note.
    CHECK(sh(f, "shell", R"({"command":"seq 1 40000"})", &r) && has(&r, "omitted") && has(&r, "\n40000") && r.text.count < 70 * 1024);

    // Background jobs.
    CHECK(sh(f, "shell", R"({"command":"echo start; sleep 1; echo done","run_in_background":true})", &r) && has(&r, "background shell 1"));
    CHECK(sh(f, "shell_output", R"({"id":"1","wait":10000})", &r) && has(&r, "start") && has(&r, "done") && has(&r, "exited with code 0"));
    CHECK(sh(f, "shell_output", R"({"id":1})", &r) && has(&r, "no new output") && has(&r, "exited"));
    CHECK(sh(f, "shell", R"({"command":"echo up; sleep 30","run_in_background":true})", &r) && has(&r, "background shell 2"));
    CHECK(sh(f, "shell_output", R"({"id":"bash_2","wait":300})", &r) && has(&r, "still running"));
    t0 = timer_now();
    CHECK(sh(f, "shell_kill", R"({"id":"2"})", &r) && has(&r, "stopped"));
    CHECK(timer_now() - t0 < 10.0);
    CHECK(sh(f, "shell_output", R"({"id":"2"})", &r) && has(&r, "exited"));
    CHECK(!sh(f, "shell_output", R"({"id":"99"})", &r));
    CHECK(sh(f, "shell", R"({"command":"sleep 30","run_in_background":true})", &r));
    bgjobs_free(&f->jobs);      // kills the running one
    CHECK(f->jobs.next_id == 0 && f->jobs.jobs[0].id == 0);
    tool_result_free(&r);
    free(f);
}

namespace {
struct BgEvents {
    volatile long started, output, exited, stopped;
};
void on_bg(void* user, u8 ev) {
    BgEvents* e = (BgEvents*)user;
    if (ev == BGE_STARTED) InterlockedIncrement(&e->started);
    else if (ev == BGE_OUTPUT) InterlockedIncrement(&e->output);
    else if (ev == BGE_EXIT) InterlockedIncrement(&e->exited);
    else if (ev == BGE_STOPPED) InterlockedIncrement(&e->stopped);
}
bool wait_count(volatile long* v, long n, u32 ms) {
    for (u32 t = 0; t < ms && *v < n; t += 10) Sleep(10);
    return *v >= n;
}
}  // namespace

TEST(test_tools_shell_bg_table, "agent: background shell table (events, reports, list, stop)") {
    ShellFx* f = shell_fx("tshell-bgtable", false);
    BgEvents ev = {};
    f->jobs.on_event = on_bg;
    f->jobs.user = &ev;
    ToolResult r = {};
    Vec<char> rep = {}, cmd = {}, cwd = {}, out = {};
    CHECK(sh(f, "shell", R"({"command":"echo line-one& echo line-two","run_in_background":true,"description":"two lines"})", &r));
    CHECK(has(&r, "background shell 1") && has(&r, "don't poll"));
    CHECK(wait_count(&ev.exited, 1, 10000) && ev.started == 1 && ev.output >= 1 && ev.stopped == 0);
    BgJobInfo info[BGJOB_MAX];
    u32 gen = 0;
    CHECK(bgjobs_list(&f->jobs, info, BGJOB_MAX, &gen) == 1 && gen > 0);
    CHECK(info[0].id == 1 && info[0].state == BGJ_EXITED && info[0].exit_code == 0 && info[0].end_ms >= info[0].start_ms);
    CHECK(!strcmp(info[0].description, "two lines") && strstr(info[0].command, "echo line-one"));
    CHECK(bgjobs_detail(&f->jobs, 1, &info[0], &cmd, &cwd, &out));
    CHECKF(out.data && strstr(out.data, "line-one\nline-two"), "got %s", out.data);
    CHECK(!strcmp(cwd.data, f->root));
    // Reported once, with the last output.
    CHECK(bgjobs_have_report(&f->jobs));
    CHECK(bgjobs_take_report(&f->jobs, &rep) == 1);
    CHECKF(strstr(rep.data, "Background shell 1 exited with code 0") && strstr(rep.data, "line-two"), "got %s", rep.data);
    CHECK(!bgjobs_have_report(&f->jobs) && bgjobs_take_report(&f->jobs, &rep) == 0);
    // shell_output still has everything the agent didn't read.
    CHECK(sh(f, "shell_output", R"({"id":1})", &r) && has(&r, "line-one") && has(&r, "exited with code 0"));

    // A job read to its end through shell_output isn't reported again.
    CHECK(sh(f, "shell", R"({"command":"ping -n 2 127.0.0.1 >nul & exit 3","run_in_background":true})", &r) && has(&r, "background shell 2"));
    CHECK(sh(f, "shell_output", R"({"id":2,"wait":15000})", &r) && has(&r, "exited with code 3"));
    Sleep(200);
    CHECK(!bgjobs_have_report(&f->jobs));

    // Stopped by the user: BGE_STOPPED, reported as such; running jobs list first.
    CHECK(sh(f, "shell", R"({"command":"ping -n 30 127.0.0.1 >nul","run_in_background":true})", &r) && has(&r, "background shell 3"));
    CHECK(bgjobs_list(&f->jobs, info, BGJOB_MAX, nullptr) == 3 && info[0].id == 3 && info[0].state == BGJ_RUNNING);
    CHECK(!bgjobs_stop(&f->jobs, 1) && bgjobs_stop(&f->jobs, 3));
    CHECK(wait_count(&ev.stopped, 1, 10000));
    CHECK(bgjobs_list(&f->jobs, info, BGJOB_MAX, nullptr) == 3 && info[0].id == 3 && info[0].state == BGJ_KILLED && info[0].by_user);
    rep.count = 0;
    CHECK(bgjobs_take_report(&f->jobs, &rep) == 1 && strstr(rep.data, "Background shell 3 was stopped by the user"));
    CHECK(sh(f, "shell_kill", R"({"id":3})", &r) && has(&r, "stopped by the user"));
    CHECKF(ev.exited >= 1 && ev.exited <= 2, "%ld", ev.exited);  // 1; 2 only when its wait won the race with shell_output

    // Slots: 16 at most running; ended ones are reused.
    for (u32 i = 0; i < BGJOB_MAX; ++i) CHECK(sh(f, "shell", R"({"command":"ping -n 30 127.0.0.1 >nul","run_in_background":true})", &r));
    CHECK(!sh(f, "shell", R"({"command":"echo x","run_in_background":true})", &r) && has(&r, "Too many"));
    bgjobs_free(&f->jobs);
    CHECK(f->jobs.next_id == 0 && !f->jobs.on_event);
    vec_free(&rep);
    vec_free(&cmd);
    vec_free(&cwd);
    vec_free(&out);
    tool_result_free(&r);
    free(f);
}
