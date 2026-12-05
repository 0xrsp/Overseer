// Program detection + `--version` probes for the Tools / Setup windows (tool_status.h).
#include "app/tool_status.h"
#include "agent/gitbash.h"
#include "zc/proc.h"
#include "app/app.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 VERSION_TIMEOUT_MS = 8000;

struct ToolRow {
    const char* name;
    const char* title;
    u8 group;
    const char* bundled;        // file under the bin dir (bundled programs), else null
    const char* what;
    const char* url;
    const char* install;
    bool versions_txt;          // no --version: the bundled copy's version from <bin>\VERSIONS.txt
};

const ToolRow ROWS[] = {
    { "rg", "ripgrep", TG_BUNDLED, "rg.exe", "Fast content search; the grep tool uses it.", "https://github.com/BurntSushi/ripgrep", nullptr },
    { "fd", "fd", TG_BUNDLED, "fd.exe", "Fast file finder for the agent's shell.", "https://github.com/sharkdp/fd", nullptr },
    { "jq", "jq", TG_BUNDLED, "jq.exe", "JSON processor for the agent's shell.", "https://jqlang.org", nullptr },
    { "python", "Python", TG_BUNDLED, "python\\python3.exe", "Embeddable CPython, standard library only: the agent's scratch scripts.",
      "https://www.python.org", nullptr },
    { "peregrine-cli", "Peregrine", TG_BUNDLED, "peregrine-cli.exe",
      "Reverse engineering (disassembler, decompiler, emulator): the agents' peregrine MCP tools.",
      "https://github.com/0xrsp/peregrine-decomp", nullptr, true },
    { "git", "Git for Windows", TG_GIT, nullptr, "git, and Git Bash: the agent's shell (Claude Code needs it too).",
      "https://git-scm.com/download/win", "winget install --id Git.Git -e --source winget" },
    { "claude", "Claude Code", TG_HARNESS, nullptr, "Harness for Claude plan accounts (run unmodified).",
      "https://docs.anthropic.com/en/docs/claude-code/setup", nullptr },
    { "codex", "Codex CLI", TG_HARNESS, nullptr, "Harness for ChatGPT plan accounts (run unmodified).", "https://github.com/openai/codex",
      "npm install -g @openai/codex" },
    { "agy", "Antigravity", TG_HARNESS, nullptr, "Harness for Google AI plan accounts (run unmodified).", "https://antigravity.google/", nullptr },
    { "node", "Node.js", TG_RUNTIME, nullptr, "Only for npm-packaged MCP servers (npx ...) and npm-only adapters.", "https://nodejs.org",
      "winget install --id OpenJS.NodeJS.LTS -e --source winget" },
    { "uv", "uv", TG_RUNTIME, nullptr, "Only for Python-packaged MCP servers (uvx ...) and scripts needing pip packages.",
      "https://docs.astral.sh/uv/", "winget install --id astral-sh.uv -e --source winget" },
};
constexpr u32 ROW_COUNT = ARRAY_COUNT(ROWS);
static_assert(ROW_COUNT <= TOOL_STATUS_MAX, "tool rows");
}  // namespace

static SRWLOCK s_lock = SRWLOCK_INIT;
static ToolInfo s_info[ROW_COUNT];
static volatile LONG s_busy;

bool tool_bundled_bin_dir(char* out, u32 cap) {
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (!slash) return false;
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - exe), L"bin");
    const DWORD attr = GetFileAttributesW(exe);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    return utf8_from_wide_trunc(out, cap, exe) > 0;
}

bool tool_git_bash(char* out, u32 cap) {
    char v[8];
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_NO_GIT", v, sizeof(v));
    if (n && n < sizeof(v) && v[0] == '1') return false;
    return gitbash_find(out, cap);
}

bool tool_run_in_console(const char* command, const char* title, char* err, u32 cap) {
    wchar_t comspec[MAX_PATH], cmd_w[1024], title_w[160], cmdline[1200];
    const DWORD n = GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH);
    if (!n || n >= MAX_PATH) wcscpy_s(comspec, L"cmd.exe");
    if (!wide_from_utf8_trunc(cmd_w, 1024, command) || !wide_from_utf8_trunc(title_w, 160, title)) {
        str_copy(err, cap, "Command too long.");
        return false;
    }
    swprintf_s(cmdline, L"\"%s\" /k %s", comspec, cmd_w);
    STARTUPINFOW si = { sizeof(si) };
    si.lpTitle = title_w;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(nullptr, cmdline, nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi)) {
        snprintf(err, cap, "Couldn't start the console (error %lu).", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// First non-empty line of `<path> --version` (.cmd / .bat through cmd.exe), trimmed and bounded.
static void run_version(const char* path, char* out, u32 cap) {
    out[0] = 0;
    Vec<char> cmd = {};
    const char* ext = strrchr(path, '.');
    if (ext && (str_ieq(ext, ".cmd") || str_ieq(ext, ".bat"))) {
        char comspec[MAX_PATH];
        if (!str_expand_env(comspec, sizeof(comspec), "%ComSpec%") || comspec[0] == '%') str_copy(comspec, sizeof(comspec), "cmd.exe");
        cmdline_arg(&cmd, comspec);
        buf_printf(&cmd, " /d /s /c \"\"%s\" --version\"", path);
    } else {
        cmdline_arg(&cmd, path);
        cmdline_arg(&cmd, "--version");
    }
    vec_push(&cmd, '\0');
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.head_cap = 4096;
    o.tail_cap = 256;
    static const char* const ENV[] = { "NO_COLOR=1", "NO_UPDATE_NOTIFIER=1" };
    o.env = ENV;
    o.env_count = ARRAY_COUNT(ENV);
    Proc* p = (Proc*)calloc(1, sizeof(Proc));
    char err[256];
    if (p && proc_spawn(p, &o, err, sizeof(err))) {
        i32 code = 0;
        if (proc_wait(p, VERSION_TIMEOUT_MS, &code)) proc_wait_output(p, 1000);
        Vec<char> text = {};
        proc_take(p, &text);
        proc_close(p);
        const char* s = text.data ? text.data : "";
        const char* end = s + text.count;
        while (s < end && (*s == '\n' || *s == '\r' || *s == ' ')) ++s;
        u32 len = 0;
        while (s + len < end && s[len] != '\n' && s[len] != '\r') ++len;
        if (len >= cap) len = cap - 1;
        for (u32 i = 0; i < len; ++i) out[i] = (u8)s[i] < 0x20 ? ' ' : s[i];
        out[len] = 0;
        vec_free(&text);
    }
    free(p);
    vec_free(&cmd);
}

static bool find_on_path(const char* name, char* out, u32 cap) {
    static const char* const EXTS[] = { ".exe", ".cmd" };
    for (const char* e : EXTS) {
        char file[64];
        snprintf(file, sizeof(file), "%s%s", name, e);
        // The Microsoft Store's python.exe / python3.exe aliases only open the Store.
        if (proc_find_exe(file, nullptr, out, cap) && !strstr(out, "\\WindowsApps\\")) return true;
    }
    return false;
}

static void locate(const ToolRow* r, const char* bin, ToolInfo* t) {
    t->state = TS_MISSING;
    t->path[0] = 0;
    if (r->bundled && bin[0]) {
        snprintf(t->path, sizeof(t->path), "%s\\%s", bin, r->bundled);
        if (path_is_file(t->path)) {
            t->state = TS_BUNDLED;
            return;
        }
    }
    if (r->group == TG_GIT) {
        char bash[512];
        if (!tool_git_bash(bash, sizeof(bash))) return;
        char* tail = strstr(bash, "\\bin\\bash.exe");
        if (tail) *tail = 0;
        snprintf(t->path, sizeof(t->path), "%s\\cmd\\git.exe", bash);
        if (!path_is_file(t->path) && !proc_find_exe("git.exe", nullptr, t->path, sizeof(t->path))) str_copy(t->path, sizeof(t->path), bash);
        t->state = TS_FOUND;
        return;
    }
    if (find_on_path(r->name, t->path, sizeof(t->path))) t->state = TS_FOUND;
    else t->path[0] = 0;
}

// "<name> <version>" line of <bin>\VERSIONS.txt (cmake/bundle.cmake).
static void bundled_version(const char* bin, const char* name, char* out, u32 cap) {
    out[0] = 0;
    char path[600], text[1024];
    snprintf(path, sizeof(path), "%s\\VERSIONS.txt", bin);
    if (file_read_head(path, text, sizeof(text)) == ~0u) return;
    const u32 n = (u32)strlen(name);
    for (const char* l = text; *l;) {
        const char* nl = strchr(l, '\n');
        const u32 len = nl ? (u32)(nl - l) : (u32)strlen(l);
        if (len > n + 1 && !strncmp(l, name, n) && l[n] == ' ') {
            u32 v = len - n - 1;
            while (v && (l[n + v] == '\r' || l[n + v] == ' ')) --v;
            snprintf(out, cap, "%.*s", (int)v, l + n + 1);
            return;
        }
        l = nl ? nl + 1 : l + len;
    }
}

static DWORD WINAPI probe_main(void*) {
    char bin[512] = {};
    if (!tool_bundled_bin_dir(bin, sizeof(bin))) bin[0] = 0;
    ToolInfo found[ROW_COUNT];
    for (u32 i = 0; i < ROW_COUNT; ++i) {           // locate everything first (cheap), then the slow --version runs
        found[i] = {};
        locate(&ROWS[i], bin, &found[i]);
        AcquireSRWLockExclusive(&s_lock);
        s_info[i].state = found[i].state;
        str_copy(s_info[i].path, sizeof(s_info[i].path), found[i].path);
        s_info[i].version[0] = 0;
        s_info[i].version_pending = found[i].state != TS_MISSING;
        ReleaseSRWLockExclusive(&s_lock);
    }
    app_wake();
    for (u32 i = 0; i < ROW_COUNT; ++i) {
        if (found[i].state == TS_MISSING) continue;
        char v[96];
        if (!ROWS[i].versions_txt) run_version(found[i].path, v, sizeof(v));
        else if (found[i].state == TS_BUNDLED) bundled_version(bin, ROWS[i].name, v, sizeof(v));
        else v[0] = 0;
        AcquireSRWLockExclusive(&s_lock);
        str_copy(s_info[i].version, sizeof(s_info[i].version), v);
        s_info[i].version_pending = false;
        ReleaseSRWLockExclusive(&s_lock);
        app_wake();
    }
    InterlockedExchange(&s_busy, 0);
    app_wake();
    return 0;
}

void tool_status_refresh() {
    if (InterlockedCompareExchange(&s_busy, 1, 0) != 0) return;
    HANDLE th = CreateThread(nullptr, 256 * 1024, probe_main, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (th) CloseHandle(th);
    else InterlockedExchange(&s_busy, 0);
}

bool tool_status_busy() { return s_busy != 0; }

u32 tool_status_count() { return ROW_COUNT; }

void tool_status_get(u32 i, ToolInfo* out) {
    *out = {};
    if (i >= ROW_COUNT) return;
    AcquireSRWLockShared(&s_lock);
    *out = s_info[i];
    ReleaseSRWLockShared(&s_lock);
    const ToolRow* r = &ROWS[i];
    out->name = r->name;
    out->title = r->title;
    out->what = r->what;
    out->url = r->url;
    out->install = r->install;
    out->group = r->group;
}
