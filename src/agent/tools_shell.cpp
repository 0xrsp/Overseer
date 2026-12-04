// shell, shell_output, shell_kill: commands through Git Bash (cmd.exe fallback) with pipes, a timeout and background
// jobs. The command reaches bash through an environment variable (`bash -c 'eval "$ADE_SHELL_COMMAND"'`), so no
// command-line quoting layer can alter it.
#include "agent/glob.h"
#include "agent/tool.h"
#include "core/str.h"
#include "core/timer.h"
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

// Strips ANSI escape sequences, turns CRLF into LF, and applies lone CRs (progress bars) by dropping the overwritten
// part of the line. Trailing blank space is trimmed.
static void clean_output(const char* s, u32 n, Vec<char>* out) {
    const u32 base = out->count;
    for (u32 i = 0; i < n; ++i) {
        const char c = s[i];
        if (c == 0x1B && i + 1 < n) {
            const char k = s[i + 1];
            if (k == '[') {             // CSI: parameters, then a final byte 0x40..0x7E
                i += 2;
                while (i < n && !((u8)s[i] >= 0x40 && (u8)s[i] <= 0x7E)) ++i;
            } else if (k == ']') {      // OSC: until BEL or ESC backslash
                i += 2;
                while (i < n && s[i] != 0x07 && !(s[i] == 0x1B && i + 1 < n && s[i + 1] == '\\')) ++i;
                if (i < n && s[i] == 0x1B) ++i;
            } else {
                ++i;
            }
            continue;
        }
        if (c == '\r') {
            if (i + 1 < n && s[i + 1] == '\n') continue;
            if (i + 1 == n) continue;
            u32 k = out->count;     // carriage return: the rest of the line overwrites it
            while (k > base && out->data[k - 1] != '\n') --k;
            out->count = k;
            continue;
        }
        if (c == 0x07 || c == 0x08) continue;
        buf_append(out, &c, 1);
    }
    while (out->count > base && (out->data[out->count - 1] == '\n' || out->data[out->count - 1] == ' ' || out->data[out->count - 1] == '\t'))
        --out->count;
    if (out->data) out->data[out->count] = 0;
}

static void take_clean(Proc* p, ToolResult* out) {
    Vec<char> raw = {};
    proc_take(p, &raw);
    clean_output(raw.data ? raw.data : "", raw.count, &out->text);
    vec_free(&raw);
}

static void shorten_command(const char* command, char* out, u32 cap) {
    const u32 n = str_copy(out, cap, command);
    for (u32 i = 0; i < n; ++i)
        if (out[i] == '\n' || out[i] == '\r' || out[i] == '\t') out[i] = ' ';
}

static bool spawn_shell(ToolCtx* ctx, const JsonDoc* a, u32 o, const char* command, Proc* p, bool live, ToolResult* out, bool* bash) {
    char cwd[PATH_CAP];
    if (!tool_path(ctx, targ_str(a, o, "cwd"), true, cwd, PATH_CAP, out)) return false;
    ShellLaunch l;
    if (!prepare(ctx, command, &l, out)) return false;
    ProcOpts po = {};
    po.cmdline = l.cmdline.data;
    po.cwd = cwd;
    po.path_prepend = l.path_prepend[0] ? l.path_prepend : nullptr;
    po.env = l.env;
    po.env_count = l.env_count;
    if (live) {
        po.on_out = ctx->on_output;
        po.user = ctx->user;
    }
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
    BgJob* slot = nullptr;
    for (u32 i = 0; i < BGJOB_MAX && !slot; ++i) {
        BgJob* j = &ctx->jobs->jobs[i];
        if (!j->id || (j->exited && j->exit_reported)) slot = j;
    }
    if (!slot) { tres_error(out, "Too many background shells (%u). Stop some with shell_kill first", BGJOB_MAX); return; }
    proc_close(&slot->proc);
    *slot = {};
    bool bash = false;
    if (!spawn_shell(ctx, a, o, command, &slot->proc, false, out, &bash)) {
        *slot = {};
        return;
    }
    slot->id = ++ctx->jobs->next_id;
    shorten_command(command, slot->command, sizeof(slot->command));
    tres_printf(out, "Started background shell %u%s. Read its output with shell_output (id %u); stop it with shell_kill.", slot->id,
                bash ? "" : " (Git Bash not found: running under cmd.exe)", slot->id);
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
    if (!spawn_shell(ctx, a, o, command, &p, true, out, &bash)) return;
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

static BgJob* find_job(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    if (!ctx->jobs) { tres_error(out, "Background shells are not available in this session"); return nullptr; }
    const u32 n = json_get(a, o, "id");
    const char* s = json_str(a, n);
    while (*s && (*s < '0' || *s > '9')) ++s;   // accept "3", 3 and "bash_3"
    const u32 id = (u32)strtoul(s, nullptr, 10);
    for (u32 i = 0; i < BGJOB_MAX && id; ++i)
        if (ctx->jobs->jobs[i].id == id) return &ctx->jobs->jobs[i];
    tres_error(out, "No background shell with id %s", json_str(a, n));
    return nullptr;
}

static void run_shell_output(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    BgJob* j = find_job(ctx, a, o, out);
    if (!j) return;
    if (!j->exited) {
        u64 wait = 0;
        targ_u64(a, o, "wait", &wait);
        if (wait > SHELL_WAIT_MAX_MS) wait = SHELL_WAIT_MAX_MS;
        const f64 start = timer_now();
        bool done = proc_wait(&j->proc, 0, &j->exit_code);
        while (!done && (timer_now() - start) * 1000.0 < (f64)wait && !tool_cancelled(ctx)) done = proc_wait(&j->proc, 50, &j->exit_code);
        if (done) {
            proc_wait_output(&j->proc, 500);
            proc_kill(&j->proc);
            proc_wait_output(&j->proc, 2000);
            j->exited = true;
        }
    }
    if (j->proc.process) take_clean(&j->proc, out);
    if (!out->text.count) tres_append(out, "(no new output)", 15);
    if (j->exited) {
        proc_close(&j->proc);
        j->exit_reported = true;
        tres_printf(out, "\n[Background shell %u has exited with code %d]", j->id, j->exit_code);
    } else {
        tres_printf(out, "\n[Background shell %u is still running]", j->id);
    }
}

static void run_shell_kill(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    BgJob* j = find_job(ctx, a, o, out);
    if (!j) return;
    if (j->exited) {
        tres_printf(out, "Background shell %u had already exited (code %d).", j->id, j->exit_code);
    } else {
        proc_kill(&j->proc);
        tres_printf(out, "Background shell %u was stopped (process tree killed).", j->id);
        j->exited = true;
        j->exit_code = -1;
    }
    proc_close(&j->proc);
    j->exit_reported = true;
}

void bgjobs_free(BgJobs* jobs) {
    for (u32 i = 0; i < BGJOB_MAX; ++i) proc_close(&jobs->jobs[i].proc);
    *jobs = {};
}

static const ToolDef s_shell = {
    "shell",
    "Runs a command in Git Bash (bash -c) and returns its combined stdout + stderr and exit code. Use POSIX syntax "
    "and forward slashes (C:/x or /c/x); Windows programs work too. The working directory is the project folder (or "
    "cwd); each call starts a fresh shell, so cd / exported variables don't carry over - chain with && instead. stdin "
    "is empty: never run interactive commands (editors, pagers, prompts; pass -y / --no-edit style flags). Timeout "
    "default 120000 ms, max 600000; on timeout the whole process tree is killed. Processes still running when the "
    "command ends are killed too: start servers and watchers with run_in_background and poll them with shell_output. "
    "Output keeps the first and last ~30 KB. Prefer the read / glob / grep / list tools over cat / find / grep for "
    "looking at files. Quote paths that contain spaces.",
    R"J({"type":"object","properties":{)J"
    R"J("command":{"type":"string","description":"The bash command line to run"},)J"
    R"J("description":{"type":"string","description":"5-10 word summary of what the command does, shown to the user"},)J"
    R"J("cwd":{"type":"string","description":"Working directory (default: the project folder)"},)J"
    R"J("timeout":{"type":"integer","description":"Timeout in milliseconds (default 120000, max 600000)"},)J"
    R"J("run_in_background":{"type":"boolean","description":"Start it in the background and return a job id at once"}},)J"
    R"J("required":["command"]})J",
    TOOL_EXEC,
    "command",
    run_shell,
};
TOOL_REGISTER(s_shell);

static const ToolDef s_shell_output = {
    "shell_output",
    "Returns the new output of a background shell since the last call, and whether it is still running (or its exit "
    "code). wait (milliseconds, max 60000) blocks until the job exits or the time is up - use it instead of sleeping "
    "in the shell.",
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
