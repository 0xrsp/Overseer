// Child processes with pipes in a kill-on-close job (see proc.h).
#include "agent/proc.h"
#include "core/json.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>

namespace {
constexpr u32 DEFAULT_CAP = 30 * 1024;
constexpr u32 PIPE_SIZE = 64 * 1024;
}  // namespace

// ---- capture ----

static bool cap_init(OutCap* c, u32 head, u32 tail) {
    *c = {};
    c->head_cap = head ? head : DEFAULT_CAP;
    c->tail_cap = tail ? tail : DEFAULT_CAP;
    c->head = (char*)malloc(c->head_cap);
    c->tail = (char*)malloc(c->tail_cap);
    return c->head && c->tail;
}

static void cap_free(OutCap* c) {
    free(c->head);
    free(c->tail);
    *c = {};
}

static void cap_add(OutCap* c, const char* s, u32 n) {
    c->total += n;
    const u32 h = c->head_cap - c->head_len < n ? c->head_cap - c->head_len : n;
    memcpy(c->head + c->head_len, s, h);
    c->head_len += h;
    s += h;
    n -= h;
    if (!n) return;
    if (n >= c->tail_cap) {     // only the last tail_cap bytes survive
        memcpy(c->tail, s + n - c->tail_cap, c->tail_cap);
        c->tail_pos = 0;
        c->tail_len = c->tail_cap;
        return;
    }
    for (u32 i = 0; i < n;) {
        const u32 at = (c->tail_pos + c->tail_len) % c->tail_cap;
        const u32 room = c->tail_cap - at;
        const u32 chunk = n - i < room ? n - i : room;
        memcpy(c->tail + at, s + i, chunk);
        i += chunk;
        const u32 grown = c->tail_len + chunk;
        if (grown > c->tail_cap) {
            c->tail_pos = (c->tail_pos + grown - c->tail_cap) % c->tail_cap;
            c->tail_len = c->tail_cap;
        } else {
            c->tail_len = grown;
        }
    }
}

static void cap_take(OutCap* c, Vec<char>* out) {
    buf_append(out, c->head, c->head_len);
    const u64 omitted = c->total - c->head_len - c->tail_len;
    // Don't start the tail inside a UTF-8 sequence when bytes were dropped before it.
    u32 skip = 0;
    if (omitted)
        while (skip < c->tail_len && skip < 3 && ((u8)c->tail[(c->tail_pos + skip) % c->tail_cap] & 0xC0) == 0x80) ++skip;
    if (omitted) buf_printf(out, "\n\n... [%llu bytes of output omitted] ...\n\n", (unsigned long long)(omitted + skip));
    for (u32 i = skip; i < c->tail_len;) {
        const u32 at = (c->tail_pos + i) % c->tail_cap;
        const u32 chunk = (c->tail_cap - at) < (c->tail_len - i) ? c->tail_cap - at : c->tail_len - i;
        buf_append(out, c->tail + at, chunk);
        i += chunk;
    }
    c->head_len = c->tail_len = c->tail_pos = 0;
    c->total = 0;
}

// ---- spawn ----

static DWORD WINAPI reader_main(void* arg) {
    ProcStream* s = (ProcStream*)arg;
    char buf[8192];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(s->pipe, buf, sizeof(buf), &got, nullptr) || !got) break;
        if (s->capture) {
            AcquireSRWLockExclusive((SRWLOCK*)&s->lock);
            cap_add(&s->cap, buf, got);
            ReleaseSRWLockExclusive((SRWLOCK*)&s->lock);
        }
        if (s->fn) s->fn(s->user, buf, got);
    }
    return 0;
}

static bool wide_dup(const char* s, Vec<wchar_t>* out) {
    out->count = 0;
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0 || !vec_reserve(out, (u32)n)) return false;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out->data, n);
    out->count = (u32)n;
    return true;
}

static u32 env_name_len(const wchar_t* e) {
    const wchar_t* eq = wcschr(e + 1, L'=');     // "=C:=C:\x" entries start with '='
    return eq ? (u32)(eq - e) : (u32)wcslen(e);
}

static bool env_name_eq(const wchar_t* a, u32 alen, const wchar_t* b, u32 blen) {
    return alen == blen && CompareStringOrdinal(a, (int)alen, b, (int)blen, TRUE) == CSTR_EQUAL;
}

// Set in every child's environment: cmd.exe, SearchPath and libuv (Node) then don't run a program found in the
// working directory (a project folder: a planted git.exe / node.exe) for a bare command name.
static const wchar_t NO_CWD_EXE_VAR[] = L"NoDefaultCurrentDirectoryInExePath";

// Inherited environment with the overrides applied, path_prepend put first on PATH and NO_CWD_EXE_VAR set.
static bool build_env(const ProcOpts* o, Vec<wchar_t>* out) {
    const u32 no_cwd_len = (u32)ARRAY_COUNT(NO_CWD_EXE_VAR) - 1;
    bool no_cwd_set = false;
    Vec<wchar_t> overrides = {};    // NUL-separated wide copies of o->env
    Vec<wchar_t> tmp = {};
    for (u32 i = 0; i < o->env_count; ++i) {
        if (!o->env[i] || !strchr(o->env[i], '=') || !wide_dup(o->env[i], &tmp)) continue;
        vec_append(&overrides, tmp.data, tmp.count);
    }
    Vec<wchar_t> prepend = {};
    const bool has_prepend = o->path_prepend && *o->path_prepend && wide_dup(o->path_prepend, &prepend);
    bool path_done = false;
    wchar_t* cur = GetEnvironmentStringsW();
    for (const wchar_t* e = cur; e && *e; e += wcslen(e) + 1) {
        const u32 nl = env_name_len(e);
        bool overridden = false;
        for (u32 i = 0; i < overrides.count; i += (u32)wcslen(overrides.data + i) + 1)
            if (env_name_eq(e, nl, overrides.data + i, env_name_len(overrides.data + i))) overridden = true;
        if (overridden) continue;
        if (env_name_eq(e, nl, NO_CWD_EXE_VAR, no_cwd_len)) no_cwd_set = true;
        if (has_prepend && env_name_eq(e, nl, L"PATH", 4)) {
            vec_append(out, L"PATH=", 5);
            vec_append(out, prepend.data, prepend.count - 1);
            vec_append(out, L";", 1);
            vec_append(out, e + nl + 1, (u32)wcslen(e + nl + 1) + 1);
            path_done = true;
            continue;
        }
        vec_append(out, e, (u32)wcslen(e) + 1);
    }
    if (cur) FreeEnvironmentStringsW(cur);
    for (u32 i = 0; i < overrides.count; i += (u32)wcslen(overrides.data + i) + 1)
        if (env_name_eq(overrides.data + i, env_name_len(overrides.data + i), NO_CWD_EXE_VAR, no_cwd_len)) no_cwd_set = true;
    if (overrides.count) vec_append(out, overrides.data, overrides.count);
    if (!no_cwd_set) {
        vec_append(out, NO_CWD_EXE_VAR, no_cwd_len);
        vec_append(out, L"=1", 3);
    }
    if (has_prepend && !path_done) {
        vec_append(out, L"PATH=", 5);
        vec_append(out, prepend.data, prepend.count);
    }
    const wchar_t z = 0;
    vec_push(out, z);
    vec_free(&overrides);
    vec_free(&tmp);
    vec_free(&prepend);
    return out->data != nullptr;
}

static bool is_file_w(const wchar_t* p) {
    const DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// `dir` + '\' + `name` into `out`; false when too long or not a file.
static bool try_dir(const wchar_t* dir, u32 dir_len, const wchar_t* name, wchar_t* out, u32 cap) {
    while (dir_len && (dir[dir_len - 1] == L'\\' || dir[dir_len - 1] == L'/')) --dir_len;
    const u32 name_len = (u32)wcslen(name);
    if (!dir_len || dir_len + 1 + name_len + 1 > cap) return false;
    memcpy(out, dir, dir_len * sizeof(wchar_t));
    out[dir_len] = L'\\';
    memcpy(out + dir_len + 1, name, (name_len + 1) * sizeof(wchar_t));
    return is_file_w(out);
}

enum ResolveResult { RESOLVE_KEEP, RESOLVE_FOUND, RESOLVE_MISSING };

// CreateProcess looks for a bare program name ("cmd.exe", "git") in the parent's current directory before System32
// and PATH, so a program planted there would run. A bare .exe / .com name is resolved here the same way minus that
// directory: the app's folder, System32, Windows, then the absolute PATH entries. KEEP: not a bare name (or another
// extension): CreateProcess decides as before.
static ResolveResult resolve_bare_program(const wchar_t* cmd, wchar_t* out, u32 cap) {
    while (*cmd == L' ' || *cmd == L'\t') ++cmd;
    const bool quoted = *cmd == L'"';
    const wchar_t* s = quoted ? cmd + 1 : cmd;
    const wchar_t* e = s;
    while (*e && (quoted ? *e != L'"' : (*e != L' ' && *e != L'\t'))) ++e;
    const u32 len = (u32)(e - s);
    wchar_t name[MAX_PATH];
    if (!len || len + 5 > MAX_PATH) return RESOLVE_KEEP;
    for (const wchar_t* c = s; c < e; ++c)
        if (*c == L'\\' || *c == L'/' || *c == L':') return RESOLVE_KEEP;
    memcpy(name, s, len * sizeof(wchar_t));
    name[len] = 0;
    const wchar_t* dot = wcsrchr(name, L'.');
    if (!dot) wcscat_s(name, L".exe");
    else if (_wcsicmp(dot, L".exe") && _wcsicmp(dot, L".com")) return RESOLVE_KEEP;

    wchar_t dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, dir, MAX_PATH);
    if (n && n < MAX_PATH) {
        wchar_t* slash = wcsrchr(dir, L'\\');
        if (slash && try_dir(dir, (u32)(slash - dir), name, out, cap)) return RESOLVE_FOUND;
    }
    n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n && n < MAX_PATH && try_dir(dir, n, name, out, cap)) return RESOLVE_FOUND;
    n = GetWindowsDirectoryW(dir, MAX_PATH);
    if (n && n < MAX_PATH && try_dir(dir, n, name, out, cap)) return RESOLVE_FOUND;

    constexpr u32 ENV_MAX = 32767;
    wchar_t* path = (wchar_t*)malloc(ENV_MAX * sizeof(wchar_t));
    if (!path) return RESOLVE_MISSING;
    ResolveResult r = RESOLVE_MISSING;
    n = GetEnvironmentVariableW(L"PATH", path, ENV_MAX);
    if (n && n < ENV_MAX) {
        for (wchar_t* p = path; *p && r != RESOLVE_FOUND;) {
            wchar_t* semi = wcschr(p, L';');
            wchar_t* next = semi ? semi + 1 : p + wcslen(p);
            if (semi) *semi = 0;
            wchar_t* d = p;
            u32 dl = (u32)wcslen(d);
            if (dl >= 2 && d[0] == L'"' && d[dl - 1] == L'"') {
                ++d;
                dl -= 2;
            }
            // Only absolute entries: a relative one ("." or "bin") means the current directory again.
            const bool absolute = (dl >= 3 && d[1] == L':' && (d[2] == L'\\' || d[2] == L'/')) || (dl >= 2 && d[0] == L'\\' && d[1] == L'\\');
            if (absolute && try_dir(d, dl, name, out, cap)) r = RESOLVE_FOUND;
            p = next;
        }
    }
    free(path);
    return r;
}

static bool make_pipe(HANDLE* read_end, HANDLE* write_end, bool child_reads) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE r, w;
    if (!CreatePipe(&r, &w, &sa, PIPE_SIZE)) return false;
    SetHandleInformation(child_reads ? w : r, HANDLE_FLAG_INHERIT, 0);   // the parent's end isn't inherited
    *read_end = r;
    *write_end = w;
    return true;
}

static bool start_reader(ProcStream* s, HANDLE pipe, bool capture, u32 head, u32 tail, ProcOutputFn fn, void* user,
                         u32 stack) {
    s->pipe = pipe;
    s->lock = nullptr;      // SRWLOCK_INIT
    s->capture = capture;
    s->fn = fn;
    s->user = user;
    if (capture && !cap_init(&s->cap, head, tail)) return false;
    s->thread = CreateThread(nullptr, stack ? stack : 64 * 1024, reader_main, s, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    return s->thread != nullptr;
}

bool proc_spawn(Proc* p, const ProcOpts* o, char* err, u32 cap) {
    *p = {};
    Vec<wchar_t> cmd = {}, cwd = {}, env = {};
    HANDLE in_r = nullptr, in_w = nullptr, out_r = nullptr, out_w = nullptr, err_r = nullptr, err_w = nullptr;
    PROCESS_INFORMATION pi = {};
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = nullptr;
    wchar_t app[1024] = L"";      // the resolved program of a bare name (resolve_bare_program)
    bool ok = false;
    const bool capture = !(o->flags & PROC_NO_CAPTURE);
    do {
        if (!o->cmdline || !wide_dup(o->cmdline, &cmd)) { str_copy(err, cap, "empty command line"); break; }
        const ResolveResult rr = resolve_bare_program(cmd.data, app, ARRAY_COUNT(app));
        if (rr == RESOLVE_MISSING) {
            snprintf(err, cap, "can't start process: the program of \"%.200s\" wasn't found", o->cmdline);
            break;
        }
        if (o->cwd && *o->cwd && !wide_dup(o->cwd, &cwd)) { str_copy(err, cap, "bad working directory"); break; }
        if (!build_env(o, &env)) { str_copy(err, cap, "out of memory"); break; }
        if (o->flags & PROC_STDIN_PIPE) {
            if (!make_pipe(&in_r, &in_w, true)) { snprintf(err, cap, "CreatePipe failed (%lu)", GetLastError()); break; }
        } else {
            SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
            in_r = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
            if (in_r == INVALID_HANDLE_VALUE) { in_r = nullptr; str_copy(err, cap, "can't open NUL"); break; }
        }
        if (!make_pipe(&out_r, &out_w, false) || ((o->flags & PROC_STDERR_SEPARATE) && !make_pipe(&err_r, &err_w, false))) {
            snprintf(err, cap, "CreatePipe failed (%lu)", GetLastError());
            break;
        }

        HANDLE inherit[3] = { in_r, out_w, err_w ? err_w : nullptr };
        const u32 ninherit = err_w ? 3 : 2;
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(size);
        if (!attrs || !InitializeProcThreadAttributeList(attrs, 1, 0, &size) ||
            !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, ninherit * sizeof(HANDLE), nullptr, nullptr)) {
            free(attrs);
            attrs = nullptr;
            str_copy(err, cap, "process attribute setup failed");
            break;
        }
        STARTUPINFOEXW si = {};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = in_r;
        si.StartupInfo.hStdOutput = out_w;
        si.StartupInfo.hStdError = err_w ? err_w : out_w;
        si.lpAttributeList = attrs;

        p->job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!p->job || !SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &li, sizeof(li))) {
            snprintf(err, cap, "job object setup failed (%lu)", GetLastError());
            break;
        }
        const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
        if (!CreateProcessW(app[0] ? app : nullptr, cmd.data, nullptr, nullptr, TRUE, flags, env.data, cwd.count ? cwd.data : nullptr,
                            &si.StartupInfo, &pi)) {
            const DWORD e = GetLastError();
            char msg[256] = "";
            wchar_t w[200];
            if (FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, w, 200, nullptr)) {
                utf8_from_wide_trunc(msg, sizeof(msg), w);
                u32 l = (u32)strlen(msg);
                while (l && (msg[l - 1] == '\n' || msg[l - 1] == '\r' || msg[l - 1] == '.')) msg[--l] = 0;
            }
            snprintf(err, cap, "can't start process: %s (%lu)", msg, e);
            break;
        }
        if (!AssignProcessToJobObject(p->job, pi.hProcess)) {
            snprintf(err, cap, "can't assign the process to a job (%lu)", GetLastError());
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            pi = {};
            break;
        }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        p->process = pi.hProcess;
        p->pid = pi.dwProcessId;
        p->in = in_w;
        in_w = nullptr;
        const u32 hc = o->head_cap, tc = o->tail_cap;
        // The streams own their pipes from here on (closed by proc_close).
        const bool out_ok = start_reader(&p->out, out_r, capture, hc, tc, o->on_out, o->user, o->reader_stack);
        out_r = nullptr;
        if (!out_ok) { str_copy(err, cap, "reader thread failed"); break; }
        if (err_r) {
            const bool err_ok = start_reader(&p->err, err_r, capture, hc, tc, o->on_err, o->user, o->reader_stack);
            err_r = nullptr;
            if (!err_ok) { str_copy(err, cap, "reader thread failed"); break; }
        }
        ok = true;
    } while (false);

    // The child's ends are closed in the parent so EOF arrives when the child side goes away.
    if (in_r) CloseHandle(in_r);
    if (out_w) CloseHandle(out_w);
    if (err_w) CloseHandle(err_w);
    if (in_w) CloseHandle(in_w);
    if (out_r) CloseHandle(out_r);
    if (err_r) CloseHandle(err_r);
    if (attrs) {
        DeleteProcThreadAttributeList(attrs);
        free(attrs);
    }
    vec_free(&cmd);
    vec_free(&cwd);
    vec_free(&env);
    if (!ok) proc_close(p);
    return ok;
}

bool proc_wait(Proc* p, u32 ms, i32* exit_code) {
    if (!p->process) return true;
    if (WaitForSingleObject(p->process, ms) != WAIT_OBJECT_0) return false;
    DWORD code = 0;
    GetExitCodeProcess(p->process, &code);
    if (exit_code) *exit_code = (i32)code;
    return true;
}

bool proc_wait_output(Proc* p, u32 ms) {
    HANDLE hs[2];
    DWORD n = 0;
    if (p->out.thread) hs[n++] = p->out.thread;
    if (p->err.thread) hs[n++] = p->err.thread;
    return !n || WaitForMultipleObjects(n, hs, TRUE, ms) == WAIT_OBJECT_0;
}

void proc_take(Proc* p, Vec<char>* out, bool err_stream) {
    ProcStream* s = err_stream ? &p->err : &p->out;
    if (!s->capture || !s->cap.head) return;
    AcquireSRWLockExclusive((SRWLOCK*)&s->lock);
    cap_take(&s->cap, out);
    ReleaseSRWLockExclusive((SRWLOCK*)&s->lock);
}

bool proc_write(Proc* p, const void* data, u32 len) {
    if (!p->in) return false;
    const u8* b = (const u8*)data;
    while (len) {
        DWORD put = 0;
        if (!WriteFile(p->in, b, len, &put, nullptr) || !put) return false;
        b += put;
        len -= put;
    }
    return true;
}

void proc_close_stdin(Proc* p) {
    if (p->in) CloseHandle(p->in);
    p->in = nullptr;
}

void proc_kill(Proc* p) {
    if (p->job) TerminateJobObject(p->job, 1);
    else if (p->process) TerminateProcess(p->process, 1);
}

bool proc_job_runs_any(const Proc* p, const char* const* exe_names, u32 n) {
    if (!p->job) return false;
    struct {
        JOBOBJECT_BASIC_PROCESS_ID_LIST head;
        ULONG_PTR more[255];
    } list = {};
    // ERROR_MORE_DATA still fills what fits.
    if (!QueryInformationJobObject(p->job, JobObjectBasicProcessIdList, &list, sizeof(list), nullptr) && GetLastError() != ERROR_MORE_DATA)
        return false;
    const DWORD count = list.head.NumberOfProcessIdsInList < 256 ? list.head.NumberOfProcessIdsInList : 256;
    for (DWORD i = 0; i < count; ++i) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)list.head.ProcessIdList[i]);
        if (!h) continue;
        wchar_t path[1024];
        DWORD len = 1024;
        const bool got = QueryFullProcessImageNameW(h, 0, path, &len);
        CloseHandle(h);
        if (!got) continue;
        const wchar_t* base = wcsrchr(path, L'\\');
        char name[260];
        if (!utf8_from_wide_trunc(name, sizeof(name), base ? base + 1 : path)) continue;
        for (u32 k = 0; k < n; ++k)
            if (str_ieq(name, exe_names[k])) return true;
    }
    return false;
}

// Returns false when the thread is still running (its stream memory must then stay allocated).
static bool join_reader(ProcStream* s) {
    if (!s->thread) return true;
    if (WaitForSingleObject(s->thread, 2000) == WAIT_TIMEOUT) {
        CancelSynchronousIo(s->thread);
        if (WaitForSingleObject(s->thread, 2000) == WAIT_TIMEOUT) return false;
    }
    CloseHandle(s->thread);
    s->thread = nullptr;
    return true;
}

static void close_stream(ProcStream* s) {
    const bool joined = join_reader(s);
    if (!joined) return;    // leak rather than free memory a stuck thread may still touch
    if (s->pipe) CloseHandle(s->pipe);
    s->pipe = nullptr;
    cap_free(&s->cap);
}

void proc_close(Proc* p) {
    proc_close_stdin(p);
    proc_kill(p);
    close_stream(&p->out);
    close_stream(&p->err);
    if (p->process) CloseHandle(p->process);
    if (p->job) CloseHandle(p->job);
    p->process = p->job = nullptr;
}

// ---- helpers ----

void cmdline_arg(Vec<char>* cmd, const char* arg) {
    if (cmd->count) buf_append(cmd, " ", 1);
    if (*arg && !strpbrk(arg, " \t\n\v\"")) {
        buf_append(cmd, arg, (u32)strlen(arg));
        return;
    }
    buf_append(cmd, "\"", 1);
    for (const char* s = arg;; ++s) {
        u32 bs = 0;
        while (*s == '\\') { ++bs; ++s; }
        if (!*s) {
            for (u32 i = 0; i < bs * 2; ++i) buf_append(cmd, "\\", 1);
            break;
        }
        const u32 n = *s == '"' ? bs * 2 + 1 : bs;
        for (u32 i = 0; i < n; ++i) buf_append(cmd, "\\", 1);
        buf_append(cmd, s, 1);
    }
    buf_append(cmd, "\"", 1);
}

bool cmdline_arg_cmd(Vec<char>* cmd, const char* arg) {
    if (strpbrk(arg, "\"%!\r\n")) return false;
    if (!*arg || strpbrk(arg, " \t\v&|<>^()")) {
        if (cmd->count) buf_append(cmd, " ", 1);
        const u32 n = (u32)strlen(arg);
        u32 bs = 0;     // backslashes before the closing quote would escape it for the program's own parser
        while (bs < n && arg[n - 1 - bs] == '\\') ++bs;
        buf_append(cmd, "\"", 1);
        buf_append(cmd, arg, n);
        for (u32 i = 0; i < bs; ++i) buf_append(cmd, "\\", 1);
        buf_append(cmd, "\"", 1);
        return true;
    }
    cmdline_arg(cmd, arg);
    return true;
}

bool proc_find_exe(const char* name, const char* bin_dir, char* out, u32 cap) {
    wchar_t wname[128], found[1024];
    if (!wide_from_utf8_trunc(wname, 128, name)) return false;
    if (bin_dir && *bin_dir) {
        wchar_t dir[1024];
        if (wide_from_utf8_trunc(dir, 1024, bin_dir)) {
            const DWORD n = SearchPathW(dir, wname, nullptr, 1024, found, nullptr);
            if (n > 0 && n < 1024) return utf8_from_wide_trunc(out, cap, found) > 0;
        }
    }
    constexpr u32 ENV_MAX = 32767;
    wchar_t* path = (wchar_t*)malloc(ENV_MAX * sizeof(wchar_t));
    if (!path) return false;
    bool ok = false;
    const DWORD n = GetEnvironmentVariableW(L"PATH", path, ENV_MAX);
    if (n > 0 && n < ENV_MAX) {
        const DWORD m = SearchPathW(path, wname, nullptr, 1024, found, nullptr);
        ok = m > 0 && m < 1024 && utf8_from_wide_trunc(out, cap, found) > 0;
    }
    free(path);
    return ok;
}
