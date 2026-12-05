// Environment block for the system prompt (env_info.h).
#include "project/env_info.h"
#include "agent/gitbash.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/prompt.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 GIT_TIMEOUT_MS = 2000;
constexpr u32 GIT_ROOTS_MAX = 4;
constexpr u32 ROOTS_LISTED_MAX = 16;

// Streaming parse of `git status --porcelain=v1 -b` (counts only, any amount of output).
struct GitStatus {
    SRWLOCK lock;
    char line[1024];
    u32 line_len;
    bool line_cut;
    char branch_line[512];
    u32 modified, added, deleted, renamed, untracked, conflicted, staged;
};

void git_line(GitStatus* g, const char* s, u32 n) {
    if (n >= 3 && s[0] == '#' && s[1] == '#' && s[2] == ' ') {
        if (!g->branch_line[0]) {
            const u32 k = n - 3 < sizeof(g->branch_line) - 1 ? n - 3 : (u32)sizeof(g->branch_line) - 1;
            memcpy(g->branch_line, s + 3, k);
            g->branch_line[k] = 0;
        }
        return;
    }
    if (n < 3) return;
    const char x = s[0], y = s[1];
    if (x == '?' && y == '?') { ++g->untracked; return; }
    if (x == '!') return;
    if (x == 'U' || y == 'U' || (x == 'A' && y == 'A') || (x == 'D' && y == 'D')) { ++g->conflicted; return; }
    if (x != ' ') ++g->staged;
    const char k = x != ' ' ? x : y;
    if (k == 'A') ++g->added;
    else if (k == 'D') ++g->deleted;
    else if (k == 'R' || k == 'C') ++g->renamed;
    else ++g->modified;
}

void git_out(void* user, const char* bytes, u32 len) {
    GitStatus* g = (GitStatus*)user;
    AcquireSRWLockExclusive(&g->lock);
    for (u32 i = 0; i < len; ++i) {
        const char c = bytes[i];
        if (c == '\n') {
            u32 n = g->line_len;
            if (n && g->line[n - 1] == '\r') --n;
            git_line(g, g->line, n);
            g->line_len = 0;
            g->line_cut = false;
        } else if (g->line_len < sizeof(g->line)) {
            g->line[g->line_len++] = c;
        }
    }
    ReleaseSRWLockExclusive(&g->lock);
}

void slashes(const char* in, char* out, u32 cap) {
    str_copy(out, cap, in);
    for (char* p = out; *p; ++p)
        if (*p == '\\') *p = '/';
}
}  // namespace

void env_windows_version(char* out, u32 cap) {
    RTL_OSVERSIONINFOW vi = {};
    vi.dwOSVersionInfoSize = sizeof(vi);
    typedef LONG(WINAPI * RtlGetVersionFn)(RTL_OSVERSIONINFOW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn fn = ntdll ? (RtlGetVersionFn)(void*)GetProcAddress(ntdll, "RtlGetVersion") : nullptr;
    if (!fn || fn(&vi) != 0) {
        str_copy(out, cap, "Windows");
        return;
    }
    wchar_t disp[32] = {};
    DWORD ubr = 0, size = sizeof(disp);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion", RRF_RT_REG_SZ,
                 nullptr, disp, &size);
    size = sizeof(ubr);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, nullptr,
                 &ubr, &size);
    char d8[64] = {};
    utf8_from_wide_trunc(d8, sizeof(d8), disp);
    const char* name = vi.dwMajorVersion == 10 && vi.dwBuildNumber >= 22000 ? "Windows 11" : vi.dwMajorVersion == 10 ? "Windows 10" : "Windows";
    snprintf(out, cap, "%s%s%s (%lu.%lu.%lu.%lu)", name, d8[0] ? " " : "", d8, vi.dwMajorVersion, vi.dwMinorVersion,
             vi.dwBuildNumber, ubr);
}

void env_date(char* out, u32 cap) {
    static const char* const DAYS[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(out, cap, "%04u-%02u-%02u (%s)", t.wYear, t.wMonth, t.wDay, DAYS[t.wDayOfWeek % 7]);
}

// git.exe in bin_dir / on PATH, else the one of the Git for Windows that provides Git Bash (that bash puts git on
// the shell's PATH even when Windows' PATH doesn't have it).
bool env_find_git(const char* bin_dir, char* out, u32 cap) {
    if (proc_find_exe("git.exe", bin_dir, out, cap)) return true;
    char bash[1024];
    if (!gitbash_find(bash, sizeof(bash))) return false;
    char* tail = strstr(bash, "\\bin\\bash.exe");
    if (!tail) return false;
    *tail = 0;
    snprintf(out, cap, "%s\\cmd\\git.exe", bash);
    return path_is_file(out);
}

bool env_git_summary(const char* root, const char* bin_dir, u32 timeout_ms, char* out, u32 cap) {
    out[0] = 0;
    char git[1024];
    if (!root || !root[0] || !env_find_git(bin_dir, git, sizeof(git))) return false;
    Vec<char> cmd = {};
    cmdline_arg(&cmd, git);
    // Runs unasked on a project that may be hostile: a core.fsmonitor in its .git/config would be a command git
    // starts for `status` (submodules get the -c too). Its clean filters (filter.<x>.clean) can still run.
    cmdline_arg(&cmd, "-c");
    cmdline_arg(&cmd, "core.fsmonitor=false");
    cmdline_arg(&cmd, "--no-optional-locks");
    cmdline_arg(&cmd, "-C");
    cmdline_arg(&cmd, root);
    cmdline_arg(&cmd, "status");
    cmdline_arg(&cmd, "--porcelain=v1");
    cmdline_arg(&cmd, "-b");
    vec_push(&cmd, '\0');
    GitStatus* g = (GitStatus*)calloc(1, sizeof(GitStatus));
    if (!g) {
        vec_free(&cmd);
        return false;
    }
    InitializeSRWLock(&g->lock);
    static const char* const ENV[] = { "GIT_OPTIONAL_LOCKS=0", "GIT_TERMINAL_PROMPT=0", "LC_ALL=C" };
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.cwd = root;
    o.env = ENV;
    o.env_count = ARRAY_COUNT(ENV);
    o.flags = PROC_NO_CAPTURE | PROC_STDERR_SEPARATE;
    o.head_cap = o.tail_cap = 1024;
    o.on_out = git_out;
    o.user = g;
    Proc* p = (Proc*)calloc(1, sizeof(Proc));
    char err[256];
    bool ok = false;
    if (p && proc_spawn(p, &o, err, sizeof(err))) {
        i32 code = -1;
        if (proc_wait(p, timeout_ms, &code) && proc_wait_output(p, 500) && code == 0) ok = true;
        proc_close(p);
    }
    free(p);
    vec_free(&cmd);
    if (ok) {
        if (g->line_len) git_out(g, "\n", 1);
        const char* b = g->branch_line;
        char branch[256] = {}, track[256] = {};
        if (!strncmp(b, "No commits yet on ", 18)) {
            snprintf(branch, sizeof(branch), "%.200s (no commits yet)", b + 18);
        } else if (!strncmp(b, "HEAD (no branch)", 16)) {
            str_copy(branch, sizeof(branch), "detached HEAD");
        } else {
            const char* dots = strstr(b, "...");
            const char* br = strchr(b, '[');
            const u32 n = (u32)(dots ? dots - b : br ? br - b : (i64)strlen(b));
            snprintf(branch, sizeof(branch), "%.*s", (int)(n < 200 ? n : 200), b);
            u32 k = (u32)strlen(branch);
            while (k && branch[k - 1] == ' ') branch[--k] = 0;
            if (br && dots) {
                const char* close = strchr(br, ']');
                const u32 up_len = (u32)(br - dots - 3);
                snprintf(track, sizeof(track), " (%.*s vs %.*s)", (int)(close ? close - br - 1 : 0), br + 1,
                         (int)(up_len > 0 ? up_len - 1 : 0), dots + 3);
            } else if (dots) {
                snprintf(track, sizeof(track), " (up to date with %.200s)", dots + 3);
            }
        }
        snprintf(out, cap, "branch %s%s; ", branch, track);
        const struct { u32 n; const char* what; } parts[] = {
            { g->modified, "modified" }, { g->added, "added" }, { g->deleted, "deleted" }, { g->renamed, "renamed" },
            { g->untracked, "untracked" }, { g->conflicted, "conflicted" },
        };
        bool any = false;
        for (const auto& pt : parts) {
            if (!pt.n) continue;
            char item[48];
            snprintf(item, sizeof(item), "%s%u %s", any ? ", " : "", pt.n, pt.what);
            str_append(out, cap, item);
            any = true;
        }
        if (!any) str_append(out, cap, "clean working tree");
        else if (g->staged) {
            char item[48];
            snprintf(item, sizeof(item), " (%u staged)", g->staged);
            str_append(out, cap, item);
        }
    }
    free(g);
    return ok;
}

namespace {
enum ProgWhere : u8 { PROG_MISSING, PROG_BUNDLED, PROG_INSTALLED };
}

// Bundled = in the app's bin dir (python: bin\python\python.exe); installed = on PATH (git: also Git for Windows).
static u8 program_where(const char* name, const char* bin_dir) {
    char path[1024], exe[64];
    snprintf(exe, sizeof(exe), "%s.exe", name);
    if (bin_dir && *bin_dir) {
        snprintf(path, sizeof(path), strcmp(name, "python") ? "%s\\%s" : "%s\\python\\%s", bin_dir, exe);
        if (path_is_file(path)) return PROG_BUNDLED;
    }
    if (!strcmp(name, "git")) return env_find_git(nullptr, path, sizeof(path)) ? PROG_INSTALLED : PROG_MISSING;
    // The Microsoft Store's python.exe alias only opens the Store.
    if (proc_find_exe(exe, nullptr, path, sizeof(path)) && !strstr(path, "\\WindowsApps\\")) return PROG_INSTALLED;
    return PROG_MISSING;
}

void env_programs(const char* bin_dir, char* out, u32 cap) {
    static const char* const NAMES[] = { "rg", "fd", "jq", "python", "git", "node", "uv" };
    char lists[3][160] = {};
    for (const char* n : NAMES) {
        char* list = lists[program_where(n, bin_dir)];
        if (list[0]) str_append(list, sizeof(lists[0]), ", ");
        str_append(list, sizeof(lists[0]), n);
        if (list == lists[PROG_BUNDLED] && !strcmp(n, "python")) str_append(list, sizeof(lists[0]), " (also python3; standard library only)");
    }
    out[0] = 0;
    static const char* const LABELS[3] = { "not found: ", "bundled with the app: ", "installed: " };
    static const u8 ORDER[3] = { PROG_BUNDLED, PROG_INSTALLED, PROG_MISSING };
    for (u8 w : ORDER) {
        if (!lists[w][0]) continue;
        if (out[0]) str_append(out, cap, "; ");
        str_append(out, cap, LABELS[w]);
        str_append(out, cap, lists[w]);
    }
}

void env_info_static(const PromptInputs* in, Vec<char>* out) {
    char buf[1024], path[1024];
    buf_printf(out, "# Environment\n\n");
    env_windows_version(buf, sizeof(buf));
    buf_printf(out, "- OS: %s\n", buf);
    if (in->shell_desc && in->shell_desc[0]) buf_printf(out, "- Shell: %s\n", in->shell_desc);
    if (in->model_desc && in->model_desc[0]) buf_printf(out, "- Model: %s\n", in->model_desc);
    if (!in->is_scratch_chat && in->root_count && in->roots[0]) {
        slashes(in->roots[0], path, sizeof(path));
        buf_printf(out, "- Project folder: %s (relative paths resolve against it)\n", path);
        for (u32 i = 1; i < in->root_count && i <= ROOTS_LISTED_MAX; ++i) {
            if (!in->roots[i]) continue;
            slashes(in->roots[i], path, sizeof(path));
            buf_printf(out, "%s%s", i == 1 ? "- More project folders: " : ", ", path);
            if (i + 1 == in->root_count || i == ROOTS_LISTED_MAX) buf_append(out, "\n", 1);
        }
    }
    env_programs(in->bin_dir, buf, sizeof(buf));
    buf_printf(out, "- Programs: %s\n", buf);
}

void env_info_dynamic(const PromptInputs* in, Vec<char>* out) {
    char buf[1024], path[1024];
    buf_printf(out, "# Session\n\n");
    env_date(buf, sizeof(buf));
    buf_printf(out, "- Date: %s\n", buf);
    if (in->root_count && in->roots[0]) {
        if (in->is_scratch_chat) {
            slashes(in->roots[0], path, sizeof(path));
            buf_printf(out, "- Scratch folder: %s (relative paths resolve against it)\n", path);
        } else {
            for (u32 i = 0; i < in->root_count && i < GIT_ROOTS_MAX; ++i) {
                if (!in->roots[i] || !env_git_summary(in->roots[i], in->bin_dir, GIT_TIMEOUT_MS, buf, sizeof(buf))) continue;
                if (i == 0) {
                    buf_printf(out, "- Git: %s\n", buf);
                } else {
                    slashes(in->roots[i], path, sizeof(path));
                    buf_printf(out, "- Git (%s): %s\n", path, buf);
                }
            }
        }
    }
}

void env_info_text(const PromptInputs* in, Vec<char>* out) {
    char buf[1024], path[1024];
    buf_printf(out, "# Environment\n\n");
    env_date(buf, sizeof(buf));
    buf_printf(out, "- Date: %s\n", buf);
    env_windows_version(buf, sizeof(buf));
    buf_printf(out, "- OS: %s\n", buf);
    if (in->shell_desc && in->shell_desc[0]) buf_printf(out, "- Shell: %s\n", in->shell_desc);
    if (in->model_desc && in->model_desc[0]) buf_printf(out, "- Model: %s\n", in->model_desc);
    if (in->root_count && in->roots[0]) {
        slashes(in->roots[0], path, sizeof(path));
        buf_printf(out, "- Project folder: %s (relative paths resolve against it)\n", path);
        for (u32 i = 1; i < in->root_count && i <= ROOTS_LISTED_MAX; ++i) {
            if (!in->roots[i]) continue;
            slashes(in->roots[i], path, sizeof(path));
            buf_printf(out, "%s%s", i == 1 ? "- More project folders: " : ", ", path);
            if (i + 1 == in->root_count || i == ROOTS_LISTED_MAX) buf_append(out, "\n", 1);
        }
        for (u32 i = 0; i < in->root_count && i < GIT_ROOTS_MAX; ++i) {
            if (!in->roots[i] || !env_git_summary(in->roots[i], in->bin_dir, GIT_TIMEOUT_MS, buf, sizeof(buf))) continue;
            if (i == 0) {
                buf_printf(out, "- Git: %s\n", buf);
            } else {
                slashes(in->roots[i], path, sizeof(path));
                buf_printf(out, "- Git (%s): %s\n", path, buf);
            }
        }
    }
    env_programs(in->bin_dir, buf, sizeof(buf));
    buf_printf(out, "- Programs: %s\n", buf);
}
