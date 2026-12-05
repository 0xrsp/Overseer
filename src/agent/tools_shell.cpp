// shell, shell_output, shell_kill: commands through Git Bash (cmd.exe fallback) with pipes, a timeout and background
// jobs. The command reaches bash through an environment variable (`bash -c 'eval "$ADE_SHELL_COMMAND"'`), so no
// command-line quoting layer can alter it.
#include "agent/glob.h"
#include "agent/tool.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u64 SHELL_TIMEOUT_DEFAULT_MS = 120000;
constexpr u64 SHELL_TIMEOUT_MIN_MS = 1000;
constexpr u64 SHELL_TIMEOUT_MAX_MS = 600000;
constexpr u64 SHELL_WAIT_MAX_MS = 60000;
constexpr u32 SHELL_CMD_MAX = 30000;      // one environment variable holds at most 32767 UTF-16 units
constexpr u32 ENV_VAR_CAP = SHELL_CMD_MAX + 32;

struct ShellLaunch {
    Vec<char> cmdline;
    char* env_cmd;          // "ADE_SHELL_COMMAND=..." (malloc)
    const char* env[8];
    u32 env_count;
    char path_prepend[2 * PATH_CAP + 16];
    bool bash;
};
}  // namespace

static void launch_free(ShellLaunch* l) {
    vec_free(&l->cmdline);
    free(l->env_cmd);
    *l = {};
}

// PATH entries put first for the shell: the bundled bin dir, then its python\ folder (embeddable CPython) when it
// is there. Empty without a bin dir.
static void shell_path_prepend(const char* bin_dir, char* out, u32 cap) {
    out[0] = 0;
    if (!bin_dir || !*bin_dir) return;
    char py[PATH_CAP];
    snprintf(py, sizeof(py), "%s\\python", bin_dir);
    str_copy(out, cap, bin_dir);
    if (path_is_dir(py) && strlen(bin_dir) + strlen(py) + 2 <= cap) {
        str_append(out, cap, ";");
        str_append(out, cap, py);
    }
}

static bool prepare(const ToolCtx* ctx, const char* command, ShellLaunch* l, ToolResult* out) {
    *l = {};
    const u32 len = (u32)strlen(command);
    if (len > SHELL_CMD_MAX) { tres_error(out, "Command too long (%u bytes, max %u); put it in a script file and run that", len, SHELL_CMD_MAX); return false; }
    l->env[l->env_count++] = "PAGER=cat";
    l->env[l->env_count++] = "GIT_PAGER=cat";
    l->env[l->env_count++] = "GIT_TERMINAL_PROMPT=0";
    l->env[l->env_count++] = "PYTHONUTF8=1";             // open() / pipes in UTF-8, not the ANSI code page
    l->env[l->env_count++] = "PYTHONDONTWRITEBYTECODE=1"; // no __pycache__ left in the project by scratch scripts
    shell_path_prepend(ctx->bin_dir, l->path_prepend, sizeof(l->path_prepend));
    if (ctx->bash_path && *ctx->bash_path) {
        l->bash = true;
        l->env_cmd = (char*)malloc(ENV_VAR_CAP);
        if (!l->env_cmd) { tres_error(out, "out of memory"); return false; }
        snprintf(l->env_cmd, ENV_VAR_CAP, "ADE_SHELL_COMMAND=%s", command);
        l->env[l->env_count++] = l->env_cmd;
        cmdline_arg(&l->cmdline, ctx->bash_path);
        cmdline_arg(&l->cmdline, "-c");
        cmdline_arg(&l->cmdline, "eval \"$ADE_SHELL_COMMAND\"");
    } else {
        char comspec[512];
        if (!str_expand_env(comspec, sizeof(comspec), "%ComSpec%") || comspec[0] == '%') str_copy(comspec, sizeof(comspec), "cmd.exe");
        cmdline_arg(&l->cmdline, comspec);
        buf_printf(&l->cmdline, " /d /s /c \"%s\"", command);
    }
    return true;
}

static void take_clean(Proc* p, ToolResult* out) {
    Vec<char> raw = {};
    proc_take(p, &raw);
    shell_clean_output(raw.data ? raw.data : "", raw.count, &out->text);
    vec_free(&raw);
}

// Starts the command; its live output goes to `on_out` (may be null). `cwd` gets the resolved working directory.
static bool spawn_shell(ToolCtx* ctx, const JsonDoc* a, u32 o, const char* command, Proc* p, ProcOutputFn on_out, void* user, char* cwd,
                        ToolResult* out, bool* bash) {
    if (!tool_path(ctx, targ_str(a, o, "cwd"), true, cwd, PATH_CAP, out)) return false;
    ShellLaunch l;
    if (!prepare(ctx, command, &l, out)) return false;
    ProcOpts po = {};
    po.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    po.cmdline = l.cmdline.data;
    po.cwd = cwd;
    po.path_prepend = l.path_prepend[0] ? l.path_prepend : nullptr;
    po.env = l.env;
    po.env_count = l.env_count;
    po.on_out = on_out;
    po.user = user;
    char err[512];
    const bool ok = proc_spawn(p, &po, err, sizeof(err));
    *bash = l.bash;
    launch_free(&l);
    if (!ok) tres_error(out, "Can't run the command: %s", err);
    return ok;
}

// ---- shell ----

static void run_background(ToolCtx* ctx, const JsonDoc* a, u32 o, const char* command, ToolResult* out) {
    if (!ctx->jobs) { tres_error(out, "Background shells are not available in this session"); return; }
    BgJob* slot = bgjob_slot(ctx->jobs);
    if (!slot) { tres_error(out, "Too many background shells (%u running). Stop some with shell_kill first", BGJOB_MAX); return; }
    bool bash = false;
    char cwd[PATH_CAP];
    if (!spawn_shell(ctx, a, o, command, &slot->proc, bgjob_on_output, slot, cwd, out, &bash)) {
        proc_close(&slot->proc);
        return;
    }
    const u32 id = bgjob_started(slot, command, targ_str(a, o, "description"), cwd);
    tres_printf(out,
                "Started background shell %u%s. You will get a message when it exits (also after your turn has ended), so "
                "don't poll or sleep to wait for it. shell_output (id %u) shows its output so far; shell_kill stops it.",
                id, bash ? "" : " (Git Bash not found: running under cmd.exe)", id);
}

static void run_shell(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    const char* command = targ_str(a, o, "command");
    if (!command || !*command) { tres_error(out, "Missing required argument: command"); return; }
    if (targ_bool(a, o, "run_in_background", false)) { run_background(ctx, a, o, command, out); return; }
    u64 timeout = SHELL_TIMEOUT_DEFAULT_MS;
    if (targ_has(a, o, "timeout") && !targ_u64(a, o, "timeout", &timeout)) { tres_error(out, "timeout must be a number of milliseconds"); return; }
    if (timeout < SHELL_TIMEOUT_MIN_MS) timeout = SHELL_TIMEOUT_MIN_MS;
    if (timeout > SHELL_TIMEOUT_MAX_MS) timeout = SHELL_TIMEOUT_MAX_MS;

    Proc p;
    bool bash = false;
    char cwd[PATH_CAP];
    if (!spawn_shell(ctx, a, o, command, &p, ctx->on_output, ctx->user, cwd, out, &bash)) return;
    const f64 start = timer_now();
    i32 code = 0;
    bool exited = false, timed_out = false, cancelled = false;
    while (!exited) {
        exited = proc_wait(&p, 50, &code);
        if (exited) break;
        if (tool_cancelled(ctx)) { cancelled = true; break; }
        if ((timer_now() - start) * 1000.0 >= (f64)timeout) { timed_out = true; break; }
    }
    // Give the output pipes a moment to drain, then end the whole tree (leftover background processes included).
    if (exited) proc_wait_output(&p, 500);
    proc_kill(&p);
    proc_wait_output(&p, 2000);
    take_clean(&p, out);
    proc_close(&p);

    if (!out->text.count) tres_append(out, "(no output)", 11);
    if (!bash) tres_printf(out, "\n[Git Bash not found: the command ran under cmd.exe]");
    if (timed_out) {
        tres_printf(out, "\n[Command timed out after %.0f s; the process tree was killed. Use a longer timeout, or run_in_background for servers / watchers]",
                    (f64)timeout / 1000.0);
        out->is_error = true;
    } else if (cancelled) {
        tres_printf(out, "\n[Cancelled by the user; the process tree was killed]");
        out->is_error = true;
    } else if (code != 0) {
        tres_printf(out, "\n[Exit code: %d]", code);
        out->is_error = true;
    }
}

// ---- background jobs ----

// The job named by the "id" argument ("3", 3 or "bash_3"). Only the worker reuses slots, so the pointer stays valid
// for this call; fields that other threads change are read under the table's lock.
static BgJob* find_job(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    if (!ctx->jobs) { tres_error(out, "Background shells are not available in this session"); return nullptr; }
    const u32 n = json_get(a, o, "id");
    const char* s = json_str(a, n);
    while (*s && (*s < '0' || *s > '9')) ++s;
    BgJob* j = bgjobs_lock_find(ctx->jobs, (u32)strtoul(s, nullptr, 10));
    bgjobs_unlock(ctx->jobs);
    if (!j) tres_error(out, "No background shell with id %s", json_str(a, n));
    return j;
}

static bool job_running(ToolCtx* ctx, BgJob* j, i32* code, bool* by_user) {
    BgJob* k = bgjobs_lock_find(ctx->jobs, j->id);
    const bool running = k && k->state == BGJ_RUNNING;
    *code = k ? k->exit_code : 0;
    *by_user = k && k->by_user;
    bgjobs_unlock(ctx->jobs);
    return running;
}

static void run_shell_output(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    BgJob* j = find_job(ctx, a, o, out);
    if (!j) return;
    i32 code = 0;
    bool by_user = false;
    if (job_running(ctx, j, &code, &by_user)) {
        u64 wait = 0;
        targ_u64(a, o, "wait", &wait);
        if (wait > SHELL_WAIT_MAX_MS) wait = SHELL_WAIT_MAX_MS;
        const f64 start = timer_now();
        bool done = proc_wait(&j->proc, 0, &code);
        while (!done && (timer_now() - start) * 1000.0 < (f64)wait && !tool_cancelled(ctx)) done = proc_wait(&j->proc, 50, &code);
        if (done) {
            proc_wait_output(&j->proc, 500);
            proc_kill(&j->proc);
            proc_wait_output(&j->proc, 2000);
            bgjob_mark_ended(j, code, false, false);
        }
    }
    take_clean(&j->proc, out);
    if (!out->text.count) tres_append(out, "(no new output)", 15);
    if (!job_running(ctx, j, &code, &by_user)) {
        bgjob_mark_ended(j, code, false, true);     // the agent has seen how it ended
        if (by_user) tres_printf(out, "\n[Background shell %u was stopped by the user]", j->id);
        else tres_printf(out, "\n[Background shell %u has exited with code %d]", j->id, code);
    } else {
        tres_printf(out, "\n[Background shell %u is still running. You will get a message when it exits: no need to poll]", j->id);
    }
}

static void run_shell_kill(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    BgJob* j = find_job(ctx, a, o, out);
    if (!j) return;
    i32 code = 0;
    bool by_user = false;
    if (!job_running(ctx, j, &code, &by_user)) {
        if (by_user) tres_printf(out, "Background shell %u had already been stopped by the user.", j->id);
        else tres_printf(out, "Background shell %u had already exited (code %d).", j->id, code);
    } else {
        proc_kill(&j->proc);
        tres_printf(out, "Background shell %u was stopped (process tree killed).", j->id);
    }
    bgjob_mark_ended(j, -1, true, true);
}

static const ToolDef s_shell = {
    "shell",
    "Runs a command in Git Bash (bash -c) and returns its combined stdout + stderr and exit code. Use POSIX syntax "
    "and forward slashes (C:/x or /c/x); Windows programs work too. The working directory is the project folder (or "
    "cwd); each call starts a fresh shell, so cd / exported variables don't carry over - chain with && instead. stdin "
    "is empty: never run interactive commands (editors, pagers, prompts; pass -y / --no-edit style flags). Timeout "
    "default 120000 ms, max 600000; on timeout the whole process tree is killed. Processes still running when the "
    "command ends are killed too: start servers, watchers and long builds / test runs with run_in_background. "
    "When a background shell exits you get a [Background task update] message with its exit code and last output, "
    "even after your turn has ended: never poll shell_output or sleep to wait for one - do other work meanwhile, or "
    "end your turn when there is nothing else to do. Output keeps the first and last ~30 KB. Prefer the read / glob / grep / list tools over cat / find / grep for "
    "looking at files. Quote paths that contain spaces.",
    R"J({"type":"object","properties":{)J"
    R"J("command":{"type":"string","description":"The bash command line to run"},)J"
    R"J("description":{"type":"string","description":"5-10 word summary of what the command does, shown to the user"},)J"
    R"J("cwd":{"type":"string","description":"Working directory (default: the project folder)"},)J"
    R"J("timeout":{"type":"integer","description":"Timeout in milliseconds (default 120000, max 600000)"},)J"
    R"J("run_in_background":{"type":"boolean","description":"Start it in the background and return a job id at once; you are told when it exits"}},)J"
    R"J("required":["command"]})J",
    TOOL_EXEC,
    "command",
    run_shell,
};
TOOL_REGISTER(s_shell);

static const ToolDef s_shell_output = {
    "shell_output",
    "Returns the new output of a background shell since the last call, and whether it is still running (or its exit "
    "code). Use it to look at a running job (a dev server's log) or to read all a finished job printed. Don't call it "
    "repeatedly to wait for a job to finish: a [Background task update] message arrives by itself when it exits. "
    "wait (milliseconds, max 60000) blocks until the job exits or the time is up.",
    R"J({"type":"object","properties":{)J"
    R"J("id":{"type":"string","description":"Job id returned by shell with run_in_background"},)J"
    R"J("wait":{"type":"integer","description":"Milliseconds to wait for the job to finish first (default 0)"}},)J"
    R"J("required":["id"]})J",
    TOOL_READONLY,
    nullptr,
    run_shell_output,
};
TOOL_REGISTER(s_shell_output);

static const ToolDef s_shell_kill = {
    "shell_kill",
    "Stops a background shell and every process it started.",
    R"J({"type":"object","properties":{)J"
    R"J("id":{"type":"string","description":"Job id returned by shell with run_in_background"}},)J"
    R"J("required":["id"]})J",
    TOOL_READONLY,
    nullptr,
    run_shell_kill,
};
TOOL_REGISTER(s_shell_kill);
