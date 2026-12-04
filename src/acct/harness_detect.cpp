// Harness launch detection (acct/harness_detect.h): adapters / vendor programs on PATH, npx fallbacks, versions.
#include "acct/harness_detect.h"
#include "acct/accounts.h"
#include "agent/proc.h"
#include "core/str.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u64 CLAUDE_MIN_FOR_ADAPTER = (2ull << 40) | (1ull << 20) | 328;   // adapter README: MCP / settings over stdin

struct DetectCache {
    SRWLOCK lock;
    bool done[HARNESS_COUNT];
    HarnessLaunch rows[HARNESS_COUNT];
    bool scanning;
    char override_cmd[2048];
    bool have_override;
    char search_dir[512];       // tests: look only here instead of PATH
};

DetectCache g_det = { SRWLOCK_INIT };

struct VendorInfo {
    const char* exe;            // vendor program base name
    const char* adapter;        // ACP adapter base name ("" = the vendor program serves ACP itself)
    const char* npm;            // npm package of the adapter
    const char* exe_env;        // variable naming the vendor program for the adapter
    const char* url;
};

const VendorInfo VENDORS[HARNESS_COUNT] = {
    {},
    { "claude", "claude-agent-acp", "@agentclientprotocol/claude-agent-acp", "CLAUDE_CODE_EXECUTABLE",
      "https://github.com/agentclientprotocol/claude-agent-acp/releases" },
    { "codex", "codex-acp", "@agentclientprotocol/codex-acp", "CODEX_PATH", "https://github.com/agentclientprotocol/codex-acp" },
    { "agy", "", "", "", "https://antigravity.google/download" },
};

// `base` + .exe / .cmd on PATH (or in `dir` when given; in the test search folder when one is set).
bool find_prog(const char* base, const char* dir, char* out, u32 cap, bool exe_only) {
    static const char* const EXTS[] = { ".exe", ".cmd" };
    char search[512];
    harness_search_dir(search, sizeof(search));
    if (!dir && search[0]) dir = search;
    for (const char* ext : EXTS) {
        if (exe_only && ext[1] == 'c') break;
        char name[96];
        snprintf(name, sizeof(name), "%s%s", base, ext);
        if (dir) {
            char p[1100];
            snprintf(p, sizeof(p), "%s\\%s", dir, name);
            if (path_is_file(p)) {
                str_copy(out, cap, p);
                return true;
            }
        } else if (proc_find_exe(name, nullptr, out, cap)) {
            return true;
        }
    }
    return false;
}

bool is_script(const char* path) {
    const char* x = strrchr(path, '.');
    return x && (!_stricmp(x, ".cmd") || !_stricmp(x, ".bat"));
}

// Command line for `prog args...`; .cmd / .bat shims (npm) run through cmd.exe.
void build_cmd(Vec<char>* cmd, const char* prog, const char* const* args, u32 n) {
    Vec<char> inner = {};
    cmdline_arg(&inner, prog);
    for (u32 i = 0; i < n; ++i) cmdline_arg(&inner, args[i]);
    if (is_script(prog)) {      // cmd /s /c "<line>": the outer quotes are stripped, the rest runs as typed
        const char head[] = "cmd.exe /d /s /c \"";
        for (const char* c = head; *c; ++c) vec_push(cmd, *c);
        vec_append(cmd, inner.data, inner.count);
        vec_push(cmd, '"');
    } else {
        vec_append(cmd, inner.data, inner.count);
    }
    vec_push(cmd, '\0');
    vec_free(&inner);
}

// First line of `<exe> --version` (5 s at most). Only for the vendors' own programs.
void probe_version(const char* exe, char* out, u32 cap) {
    out[0] = 0;
    Vec<char> cmd = {};
    const char* args[] = { "--version" };
    build_cmd(&cmd, exe, args, 1);
    ProcOpts o = {};
    o.cmdline = cmd.data;
    o.head_cap = 2048;
    o.tail_cap = 256;
    Proc p = {};
    char err[256];
    if (cmd.data && proc_spawn(&p, &o, err, sizeof(err))) {
        i32 code = 0;
        if (proc_wait(&p, 5000, &code)) {
            proc_wait_output(&p, 1000);
            Vec<char> text = {};
            proc_take(&p, &text);
            u32 n = 0;
            for (const char* c = text.data; c && c < text.data + text.count && *c && *c != '\n' && *c != '\r' && n + 1 < cap; ++c)
                if ((u8)*c >= 0x20) out[n++] = *c;
            out[n] = 0;
            vec_free(&text);
        }
        proc_close(&p);
    }
    vec_free(&cmd);
}

void add_env(HarnessLaunch* l, const char* name, const char* value) {
    if (l->env_count < HARNESS_ENV_MAX) snprintf(l->env[l->env_count++], sizeof(l->env[0]), "%s=%s", name, value);
}

void set_cmd(HarnessLaunch* l, const char* prog, const char* const* args, u32 n) {
    Vec<char> cmd = {};
    build_cmd(&cmd, prog, args, n);
    str_copy(l->cmdline, sizeof(l->cmdline), cmd.data ? cmd.data : "");
    str_copy(l->adapter, sizeof(l->adapter), prog);
    l->found = cmd.data && cmd.count < sizeof(l->cmdline);
    vec_free(&cmd);
}

void dir_of(const char* path, char* out, u32 cap) {
    str_copy(out, cap, path);
    char* s = strrchr(out, '\\');
    if (s) *s = 0;
}

void detect_one(u8 h, HarnessLaunch* l) {
    *l = {};
    l->harness = h;
    const VendorInfo* v = &VENDORS[h];
    char override_cmd[2048] = "";
    AcquireSRWLockShared(&g_det.lock);
    if (g_det.have_override) str_copy(override_cmd, sizeof(override_cmd), g_det.override_cmd);
    ReleaseSRWLockShared(&g_det.lock);
    if (!override_cmd[0]) {
        wchar_t w[2048];
        const DWORD n = GetEnvironmentVariableW(L"ADE_HARNESS_CMD", w, 2048);
        if (n && n < 2048) utf8_from_wide(override_cmd, sizeof(override_cmd), w);
    }
    if (override_cmd[0]) {
        str_copy(l->cmdline, sizeof(l->cmdline), override_cmd);
        str_copy(l->adapter, sizeof(l->adapter), "(override)");
        l->found = l->overridden = true;
        return;
    }
    str_copy(l->install_url, sizeof(l->install_url), v->url);
    const bool vendor = find_prog(v->exe, nullptr, l->vendor_exe, sizeof(l->vendor_exe), false);
    if (vendor) probe_version(l->vendor_exe, l->vendor_version, sizeof(l->vendor_version));

    if (h == HARNESS_AGY) {
        const char* args[] = { "acp" };
        if (vendor) set_cmd(l, l->vendor_exe, args, 1);
        else str_copy(l->install_hint, sizeof(l->install_hint), "Install the Antigravity CLI (agy) from antigravity.google/download.");
        return;
    }

    // The vendor program the adapter should run: only a real .exe (adapters spawn it without a shell).
    const bool vendor_exe = vendor && !is_script(l->vendor_exe);
    if (vendor_exe && h == HARNESS_CLAUDE) {
        const u64 ver = harness_version_number(l->vendor_version);
        if (ver && ver < CLAUDE_MIN_FOR_ADAPTER)
            snprintf(l->note, sizeof(l->note), "claude %s is older than 2.1.328: the adapter runs its bundled Claude Code (same login folder).",
                     l->vendor_version);
        else add_env(l, v->exe_env, l->vendor_exe);
    } else if (vendor_exe) {
        add_env(l, v->exe_env, l->vendor_exe);
    }

    char adapter[512];
    bool have = find_prog(v->adapter, nullptr, adapter, sizeof(adapter), false);
    if (!have && vendor) {      // standalone archive unpacked beside the vendor program
        char dir[512];
        dir_of(l->vendor_exe, dir, sizeof(dir));
        have = find_prog(v->adapter, dir, adapter, sizeof(adapter), true);
    }
    if (have) {
        set_cmd(l, adapter, nullptr, 0);
        return;
    }
    char npx[512];
    if (find_prog("npx", nullptr, npx, sizeof(npx), false)) {
        const char* args[] = { "-y", v->npm };
        set_cmd(l, npx, args, 2);
        l->via_npx = true;
        return;
    }
    snprintf(l->install_hint, sizeof(l->install_hint), "Install Node.js and run: npm i -g %s (or unpack the standalone %s release on PATH).",
             v->npm, v->adapter);
}

DWORD WINAPI scan_thread(void* wake) {
    for (u8 h = HARNESS_CLAUDE; h < HARNESS_COUNT; ++h) {
        HarnessLaunch* l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
        if (!l) continue;
        detect_one(h, l);
        AcquireSRWLockExclusive(&g_det.lock);
        g_det.rows[h] = *l;
        g_det.done[h] = true;
        ReleaseSRWLockExclusive(&g_det.lock);
        free(l);
    }
    AcquireSRWLockExclusive(&g_det.lock);
    g_det.scanning = false;
    ReleaseSRWLockExclusive(&g_det.lock);
    if (wake) ((void (*)())wake)();
    return 0;
}

}  // namespace

void harness_build_cmdline(Vec<char>* out, const char* prog, const char* const* args, u32 n) { build_cmd(out, prog, args, n); }

const char* harness_name(u8 h) {
    switch (h) {
        case HARNESS_CLAUDE: return "Claude Code";
        case HARNESS_CODEX: return "Codex";
        case HARNESS_AGY: return "Antigravity";
        default: return "Harness";
    }
}

u64 harness_version_number(const char* text) {
    if (!text) return 0;
    const char* c = text;
    while (*c && (*c < '0' || *c > '9')) ++c;
    u64 part[3] = {};
    u32 got = 0;
    while (got < 3 && *c >= '0' && *c <= '9') {
        u64 n = 0;
        for (u32 d = 0; *c >= '0' && *c <= '9'; ++c, ++d)
            if (d < 7) n = n * 10 + (u64)(*c - '0');
        part[got++] = n & 0xFFFFF;
        if (*c != '.') break;
        ++c;
    }
    return got >= 2 ? (part[0] << 40) | (part[1] << 20) | part[2] : 0;
}

bool harness_detect(u8 harness, HarnessLaunch* out, bool refresh) {
    *out = {};
    if (harness == HARNESS_NONE || harness >= HARNESS_COUNT) return false;
    AcquireSRWLockShared(&g_det.lock);
    const bool cached = g_det.done[harness] && !refresh;
    if (cached) *out = g_det.rows[harness];
    ReleaseSRWLockShared(&g_det.lock);
    if (cached) return out->found;
    detect_one(harness, out);
    AcquireSRWLockExclusive(&g_det.lock);
    g_det.rows[harness] = *out;
    g_det.done[harness] = true;
    ReleaseSRWLockExclusive(&g_det.lock);
    return out->found;
}

bool harness_detect_cached(u8 harness, HarnessLaunch* out, void (*wake)()) {
    *out = {};
    if (harness == HARNESS_NONE || harness >= HARNESS_COUNT) return false;
    AcquireSRWLockExclusive(&g_det.lock);
    const bool done = g_det.done[harness];
    if (done) *out = g_det.rows[harness];
    bool start = false;
    if (!done && !g_det.scanning) start = g_det.scanning = true;
    ReleaseSRWLockExclusive(&g_det.lock);
    if (start) {
        HANDLE t = CreateThread(nullptr, 0, scan_thread, (void*)wake, 0, nullptr);
        if (t) CloseHandle(t);
        else {
            AcquireSRWLockExclusive(&g_det.lock);
            g_det.scanning = false;
            ReleaseSRWLockExclusive(&g_det.lock);
        }
    }
    return done;
}

void harness_detect_reset() {
    AcquireSRWLockExclusive(&g_det.lock);
    if (!g_det.scanning) memset(g_det.done, 0, sizeof(g_det.done));
    ReleaseSRWLockExclusive(&g_det.lock);
}

void harness_set_search_dir(const char* dir) {
    AcquireSRWLockExclusive(&g_det.lock);
    str_copy(g_det.search_dir, sizeof(g_det.search_dir), dir ? dir : "");
    memset(g_det.done, 0, sizeof(g_det.done));
    ReleaseSRWLockExclusive(&g_det.lock);
}

void harness_search_dir(char* out, u32 cap) {
    AcquireSRWLockShared(&g_det.lock);
    str_copy(out, cap, g_det.search_dir);
    ReleaseSRWLockShared(&g_det.lock);
}

void harness_set_override(const char* cmdline) {
    AcquireSRWLockExclusive(&g_det.lock);
    g_det.have_override = cmdline && *cmdline;
    str_copy(g_det.override_cmd, sizeof(g_det.override_cmd), g_det.have_override ? cmdline : "");
    memset(g_det.done, 0, sizeof(g_det.done));
    ReleaseSRWLockExclusive(&g_det.lock);
}
