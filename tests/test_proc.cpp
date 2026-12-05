// Process runner (agent/proc.h): quoting, capture, exit codes, stdin pipe, env, tree kill. Uses cmd.exe only.
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

TEST(test_proc_quote, "agent: command-line quoting") {
    struct Row { const char* arg; const char* expect; };
    static const Row rows[] = {
        { "a", "a" },
        { "a b", "\"a b\"" },
        { "a\"b", "\"a\\\"b\"" },
        { "a\\", "a\\" },
        { "a b\\", "\"a b\\\\\"" },
        { "a\\\"b", "\"a\\\\\\\"b\"" },
        { "", "\"\"" },
        { "C:\\Program Files\\x.exe", "\"C:\\Program Files\\x.exe\"" },
    };
    for (const Row& r : rows) {
        Vec<char> cmd = {};
        cmdline_arg(&cmd, r.arg);
        CHECKF(cmd.data && !strcmp(cmd.data, r.expect), "cmdline_arg(%s) = %s, want %s", r.arg, cmd.data ? cmd.data : "", r.expect);
        vec_free(&cmd);
    }
    Vec<char> cmd = {};
    cmdline_arg(&cmd, "x");
    cmdline_arg(&cmd, "y z");
    CHECK(!strcmp(cmd.data, "x \"y z\""));
    vec_free(&cmd);
}

static bool run_cmd(const char* script, ProcOpts* o, Vec<char>* out, i32* code, u32 wait_ms = 10000) {
    char comspec[512];
    str_expand_env(comspec, sizeof(comspec), "%ComSpec%");
    Vec<char> cmd = {};
    cmdline_arg(&cmd, comspec);
    buf_printf(&cmd, " /d /s /c \"%s\"", script);
    o->cmdline = cmd.data;
    Proc p;
    char err[256];
    const bool ok = proc_spawn(&p, o, err, sizeof(err));
    CHECKF(ok, "spawn: %s", err);
    vec_free(&cmd);
    if (!ok) return false;
    const bool exited = proc_wait(&p, wait_ms, code);
    proc_wait_output(&p, 2000);
    proc_take(&p, out);
    proc_close(&p);
    return exited;
}

TEST(test_proc_basic, "agent: process spawn, output, exit code, env") {
    Vec<char> out = {};
    i32 code = -5;
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    CHECK(run_cmd("echo hello", &o, &out, &code) && code == 0);
    CHECK(out.data && !strncmp(out.data, "hello", 5));
    out.count = 0;
    o = {};
    CHECK(run_cmd("echo err 1>&2 & exit 3", &o, &out, &code) && code == 3);
    CHECK(out.data && strstr(out.data, "err"));     // stderr merged
    out.count = 0;
    const char* env[] = { "ADE_TEST_VAR=xyz42" };
    o = {};
    o.env = env;
    o.env_count = 1;
    o.path_prepend = "C:\\ade-marker-dir";
    CHECK(run_cmd("echo %ADE_TEST_VAR% & echo %PATH%", &o, &out, &code));
    CHECK(out.data && strstr(out.data, "xyz42") && strstr(out.data, "C:\\ade-marker-dir;"));
    out.count = 0;
    // Separate stderr.
    o = {};
    o.flags = PROC_STDERR_SEPARATE;
    {
        char comspec[512];
        str_expand_env(comspec, sizeof(comspec), "%ComSpec%");
        Vec<char> cmd = {};
        cmdline_arg(&cmd, comspec);
        buf_printf(&cmd, " /d /s /c \"echo out & echo bad 1>&2\"");
        o.cmdline = cmd.data;
        Proc p;
        char err[256];
        CHECK(proc_spawn(&p, &o, err, sizeof(err)));
        proc_wait(&p, 10000, &code);
        proc_wait_output(&p, 2000);
        Vec<char> e = {};
        proc_take(&p, &out);
        proc_take(&p, &e, true);
        CHECK(out.data && strstr(out.data, "out") && !strstr(out.data, "bad"));
        CHECK(e.data && strstr(e.data, "bad"));
        proc_close(&p);
        vec_free(&e);
        vec_free(&cmd);
    }
    vec_free(&out);
    // Bad program: error, no crash.
    Proc p;
    char err[256];
    o = {};
    o.cmdline = "C:\\definitely\\not\\here.exe";
    CHECK(!proc_spawn(&p, &o, err, sizeof(err)) && err[0]);
    proc_close(&p);
}

TEST(test_proc_capture, "agent: process output head + tail capture") {
    Vec<char> out = {};
    i32 code = 0;
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.head_cap = 1024;
    o.tail_cap = 1024;
    CHECK(run_cmd("for /L %i in (1,1,5000) do @echo line%i", &o, &out, &code, 30000));
    CHECK(out.data && strstr(out.data, "line1\r\n") && strstr(out.data, "line5000") && strstr(out.data, "bytes of output omitted"));
    CHECK(out.count < 3 * 1024);
    vec_free(&out);
}

namespace {
struct Collect {
    Vec<char> data;
    long calls;             // written on the reader thread, read after proc_close joined it
};
}  // namespace

static void collect(void* user, const char* bytes, u32 len) {
    Collect* c = (Collect*)user;
    buf_append(&c->data, bytes, len);
    ++c->calls;
}

TEST(test_proc_stdin, "agent: process stdin pipe and output callback") {
    char comspec[512];
    str_expand_env(comspec, sizeof(comspec), "%ComSpec%");
    Vec<char> cmd = {};
    cmdline_arg(&cmd, comspec);
    buf_append(&cmd, " /d /c findstr /r .", 19);
    Collect c = {};
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.flags = PROC_STDIN_PIPE | PROC_NO_CAPTURE;
    o.on_out = collect;
    o.user = &c;
    Proc p;
    char err[256];
    CHECK(proc_spawn(&p, &o, err, sizeof(err)));
    CHECK(proc_write(&p, "abc\r\nxyz\r\n", 10));
    proc_close_stdin(&p);
    i32 code = -1;
    CHECK(proc_wait(&p, 10000, &code) && code == 0);
    proc_wait_output(&p, 2000);
    Vec<char> taken = {};
    proc_take(&p, &taken);          // no capture: nothing
    CHECK(taken.count == 0);
    proc_close(&p);
    CHECK(c.data.data && strstr(c.data.data, "abc") && strstr(c.data.data, "xyz") && c.calls > 0);
    vec_free(&c.data);
    vec_free(&cmd);
}

TEST(test_proc_kill_tree, "agent: process tree kill through the job") {
    char comspec[512];
    str_expand_env(comspec, sizeof(comspec), "%ComSpec%");
    Vec<char> cmd = {};
    cmdline_arg(&cmd, comspec);
    // cmd -> ping (grandchild) keeps running for ~30 s unless the job kills it.
    buf_append(&cmd, " /d /c ping -n 30 127.0.0.1", 27);
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    Proc p;
    char err[256];
    CHECK(proc_spawn(&p, &o, err, sizeof(err)));
    i32 code = 0;
    CHECK(!proc_wait(&p, 300, &code));
    const f64 t0 = timer_now();
    proc_kill(&p);
    CHECK(proc_wait(&p, 5000, &code));
    // The pipe closes only when the grandchild is gone too.
    CHECK(proc_wait_output(&p, 5000));
    CHECK(timer_now() - t0 < 5.0);
    proc_close(&p);
    vec_free(&cmd);
}

TEST(test_proc_job_runs, "agent: programs running in a process's job (grandchildren included)") {
    char comspec[512];
    str_expand_env(comspec, sizeof(comspec), "%ComSpec%");
    Vec<char> cmd = {};
    cmdline_arg(&cmd, comspec);
    buf_append(&cmd, " /d /c ping -n 30 127.0.0.1", 27);
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    Proc p;
    char err[256];
    CHECK(proc_spawn(&p, &o, err, sizeof(err)));
    static const char* const PING[] = { "bash.exe", "ping.exe" };
    static const char* const SHELLS[] = { "bash.exe", "pwsh.exe" };
    bool seen = false;
    for (u32 i = 0; i < 100 && !seen; ++i) {       // ping starts a moment after cmd
        seen = proc_job_runs_any(&p, PING, 2);
        if (!seen) Sleep(20);
    }
    CHECK(seen);
    CHECK(!proc_job_runs_any(&p, SHELLS, 2));
    proc_kill(&p);
    CHECK(proc_wait_output(&p, 5000));
    CHECK(!proc_job_runs_any(&p, PING, 2));
    proc_close(&p);
    CHECK(!proc_job_runs_any(&p, PING, 2));        // closed: no job
    vec_free(&cmd);
}
