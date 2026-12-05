// Harness launch detection (acct/harness_detect.h): adapters / vendor programs on PATH, npx fallbacks, versions.
#include "acct/harness_detect.h"
#include "acct/accounts.h"
#include "agent/fsutil.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/fileio.h"
#include "project/paths.h"
#include <windows.h>
#include <bcrypt.h>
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

// npx / node started in an arbitrary folder (the app's current one may be a repo) would pick up that folder's
// node_modules and .npmrc: these probes run in a folder of ours, as the harness launch does (harness_conn.cpp).
const char* neutral_dir(char* buf, u32 cap) {
    return paths_data_file("harness-npx", buf, cap) && dir_create_all(buf) ? buf : nullptr;
}

// First line of `<exe> args...` (5 s at most), control characters dropped.
void probe_line(const char* exe, const char* const* args, u32 n_args, char* out, u32 cap) {
    out[0] = 0;
    Vec<char> cmd = {};
    build_cmd(&cmd, exe, args, n_args);
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.head_cap = 2048;
    o.tail_cap = 256;
    char dir[PATH_CAP];
    o.cwd = neutral_dir(dir, sizeof(dir));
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

// Only for the vendors' own programs.
void probe_version(const char* exe, char* out, u32 cap) {
    const char* args[] = { "--version" };
    probe_line(exe, args, 1, out, cap);
}

// The node.exe that actually runs scripts: version managers (nvm, volta, scoop) put a shim on PATH that starts the
// real one as its child, which would stay alive beside every agent. Node reports its own path; anything that isn't
// an existing absolute .exe keeps the shim.
void resolve_node(char* node, u32 cap) {
    const char* args[] = { "-p", "process.execPath" };
    char real[512];
    probe_line(node, args, 2, real, sizeof(real));
    const u32 n = (u32)strlen(real);
    const bool abs = (real[0] && real[1] == ':' && real[2] == '\\') || (real[0] == '\\' && real[1] == '\\');
    if (abs && n > 4 && !_stricmp(real + n - 4, ".exe") && path_is_file(real)) str_copy(node, cap, real);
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

// npm's cache folder: npm_config_cache, else %LOCALAPPDATA%\npm-cache (a cache set only in .npmrc isn't found:
// the adapter then keeps running through npx). Tests: <search dir>\npm-cache.
bool npm_cache_dir(char* out, u32 cap) {
    char search[512];
    harness_search_dir(search, sizeof(search));
    if (search[0]) return snprintf(out, cap, "%s\\npm-cache", search) < (int)cap;
    wchar_t w[1024];
    DWORD n = GetEnvironmentVariableW(L"npm_config_cache", w, 1024);
    if (n && n < 1024) return utf8_from_wide_trunc(out, cap, w) > 0;
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, 1024);
    if (!n || n >= 1024) return false;
    char base[1024];
    return utf8_from_wide_trunc(base, sizeof(base), w) && snprintf(out, cap, "%s\\npm-cache", base) < (int)cap;
}

// The folder `npx -y <pkg>` installs into: <cache>\_npx\<first 16 hex digits of sha512(pkg)> (npm's libnpmexec).
bool npx_pkg_dir(const char* pkg, char* out, u32 cap) {
    char cache[1024];
    u8 digest[64];
    if (!npm_cache_dir(cache, sizeof(cache)) ||
        BCryptHash(BCRYPT_SHA512_ALG_HANDLE, nullptr, 0, (PUCHAR)pkg, (ULONG)strlen(pkg), digest, sizeof(digest)) != 0)
        return false;
    char hex[17];
    for (u32 i = 0; i < 8; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    char rel[256];
    str_copy(rel, sizeof(rel), pkg);
    for (char* c = rel; *c; ++c)
        if (*c == '/') *c = '\\';
    return snprintf(out, cap, "%s\\_npx\\%s\\node_modules\\%s", cache, hex, rel) < (int)cap;
}

// The adapter's script in the npx cache (package.json "bin": a path, or {name: path}); false when not cached.
bool npx_cached_bin(const char* pkg, const char* bin_name, char* out, u32 cap) {
    char dir[1024], manifest[1100];
    if (!npx_pkg_dir(pkg, dir, sizeof(dir)) || snprintf(manifest, sizeof(manifest), "%s\\package.json", dir) >= (int)sizeof(manifest)) return false;
    Vec<char> text = {};
    char err[256];
    JsonDoc d = {};
    bool ok = fs_read(manifest, &text, 1u << 20, err, sizeof(err)) && json_parse(&d, text.data, text.count);
    vec_free(&text);
    if (!ok) {
        json_free(&d);
        return false;
    }
    u32 bin = json_get(&d, 0, "bin");
    if (json_kind(&d, bin) == JSON_OBJECT) bin = json_get(&d, bin, bin_name);
    char rel[512];
    str_copy(rel, sizeof(rel), json_kind(&d, bin) == JSON_STRING ? json_str(&d, bin) : "");
    json_free(&d);
    if (!rel[0] || strstr(rel, "..") || rel[0] == '/' || rel[0] == '\\' || strchr(rel, ':')) return false;
    char* r = rel;
    if (r[0] == '.' && (r[1] == '/' || r[1] == '\\')) r += 2;
    for (char* c = r; *c; ++c)
        if (*c == '/') *c = '\\';
    return snprintf(out, cap, "%s\\%s", dir, r) < (int)cap && path_is_file(out);
}

// `npx -y --package=<pkg> -- node -e 0`: npx installs a newer version into its cache when there is one, runs nothing
// of the adapter. Up to 2 min (a download); a failure leaves the cached copy as it was.
void npx_refresh(const char* npx, const char* pkg) {
    char spec[256];
    snprintf(spec, sizeof(spec), "--package=%s", pkg);
    const char* args[] = { "-y", spec, "--", "node", "-e", "0" };
    Vec<char> cmd = {};
    build_cmd(&cmd, npx, args, ARRAY_COUNT(args));
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.head_cap = o.tail_cap = 1024;
    char dir[PATH_CAP];
    o.cwd = neutral_dir(dir, sizeof(dir));
    if (!o.cwd) {
        vec_free(&cmd);
        return;
    }
    Proc p = {};
    char err[256];
    if (cmd.data && proc_spawn(&p, &o, err, sizeof(err))) {
        proc_wait(&p, 120000, nullptr);
        proc_close(&p);
    }
    vec_free(&cmd);
}

// Appends one registry Path value's entries (expanded) that `path` lacks. Entries compare case-insensitively,
// trailing backslash ignored.
void append_missing(wchar_t* path, u32 cap, HKEY root, const wchar_t* key) {
    static wchar_t raw[32768], expanded[32768];
    DWORD bytes = sizeof(raw) - sizeof(wchar_t);
    if (RegGetValueW(root, key, L"Path", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND, nullptr, raw, &bytes) != ERROR_SUCCESS)
        return;
    raw[bytes / sizeof(wchar_t)] = 0;
    const DWORD n = ExpandEnvironmentStringsW(raw, expanded, ARRAY_COUNT(expanded));
    if (!n || n > ARRAY_COUNT(expanded)) return;
    for (wchar_t* e = expanded; *e;) {
        wchar_t* end = wcschr(e, L';');
        if (end) *end = 0;
        size_t len = wcslen(e);
        while (len && (e[len - 1] == L'\\' || e[len - 1] == L' ')) --len;
        bool have = !len;
        for (const wchar_t* p = path; !have && *p;) {
            const wchar_t* pe = wcschr(p, L';');
            size_t pl = pe ? (size_t)(pe - p) : wcslen(p);
            const size_t full = pl;
            while (pl && (p[pl - 1] == L'\\' || p[pl - 1] == L' ')) --pl;
            have = pl == len && !_wcsnicmp(p, e, len);
            p += full + (pe ? 1 : 0);
        }
        const size_t cur = wcslen(path);
        if (!have && cur + len + 2 < cap) {
            if (cur && path[cur - 1] != L';') path[cur] = L';', path[cur + 1] = 0;
            wcsncat(path, e, len);
        }
        if (!end) break;
        e = end + 1;
    }
}

// Overseer keeps the PATH it was started with: a CLI installed since (agy, codex, ...) is on the user's PATH in
// the registry but not ours. Each scan adds the registry entries we lack; entries the launching shell added stay.
void refresh_path() {
    static SRWLOCK lock = SRWLOCK_INIT;
    static wchar_t path[32768];
    AcquireSRWLockExclusive(&lock);
    const DWORD n = GetEnvironmentVariableW(L"PATH", path, ARRAY_COUNT(path));
    if (n < ARRAY_COUNT(path)) {
        if (!n) path[0] = 0;
        const size_t before = wcslen(path);
        append_missing(path, ARRAY_COUNT(path), HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment");
        append_missing(path, ARRAY_COUNT(path), HKEY_CURRENT_USER, L"Environment");
        if (wcslen(path) != before) SetEnvironmentVariableW(L"PATH", path);
    }
    ReleaseSRWLockExclusive(&lock);
}

void detect_one(u8 h, HarnessLaunch* l) {
    *l = {};
    char search[512];
    harness_search_dir(search, sizeof(search));
    if (!search[0]) refresh_path();
    l->harness = h;
    const VendorInfo* v = &VENDORS[h];
    char override_cmd[2048] = "";
    AcquireSRWLockShared(&g_det.lock);
    if (g_det.have_override) str_copy(override_cmd, sizeof(override_cmd), g_det.override_cmd);
    ReleaseSRWLockShared(&g_det.lock);
    if (!override_cmd[0]) {
        wchar_t w[2048];
        const DWORD n = GetEnvironmentVariableW(L"ADE_HARNESS_CMD", w, 2048);
        if (n && n < 2048) utf8_from_wide_trunc(override_cmd, sizeof(override_cmd), w);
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
        // Once npx has the adapter in its cache, Node runs that copy directly: npx (+ cmd.exe) would otherwise stay
        // alive beside every agent for nothing (~75 MB each). npx still updates it first, as it does on each start.
        char node[512], script[1024];
        if (npx_cached_bin(v->npm, v->adapter, script, sizeof(script)) && find_prog("node", nullptr, node, sizeof(node), true)) {
            npx_refresh(npx, v->npm);
            if (npx_cached_bin(v->npm, v->adapter, script, sizeof(script))) {
                resolve_node(node, sizeof(node));
                const char* args[] = { script };
                set_cmd(l, node, args, 1);
                l->npx_cache = true;
                if (l->found) return;
            }
        }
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
