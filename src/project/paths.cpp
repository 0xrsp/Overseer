// Folder layout (paths.h).
#include "project/paths.h"
#include "zc/str.h"
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

namespace {
struct PathsState {
    bool inited, ini_none, scratch;
    char config_dir[PATH_CAP];
    char data_dir[PATH_CAP];
    char ini_file[PATH_CAP];
    char cred_prefix[64];
};
PathsState s_paths;

constexpr const char* APP_DIR = "multi-acc-ade";
constexpr const char* INI_NAME = "multi-acc-ade.ini";
// Known folder ids, defined here so no uuid.lib is needed.
const GUID ROAMING_APP_DATA = { 0x3EB685DB, 0x65F9, 0x4CF6, { 0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D } };
const GUID LOCAL_APP_DATA = { 0xF1B32785, 0x6FBA, 0x4FCF, { 0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91 } };
}  // namespace

u64 hash_fnv1a64(const void* data, u32 len) {
    const u8* p = (const u8*)data;
    u64 h = 0xCBF29CE484222325ull;
    for (u32 i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 0x100000001B3ull;
    }
    return h;
}

bool path_id_ok(const char* id) {
    if (!id || !id[0] || id[0] == '.') return false;
    u32 n = 0;
    for (; id[n]; ++n) {
        const char c = id[n];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok || n >= 64) return false;
    }
    return true;
}

static void known_folder(const GUID& id, const char* sub, char* out, u32 cap) {
    out[0] = 0;
    PWSTR w = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &w)) && w) {
        char base[PATH_CAP];
        if (utf8_from_wide_trunc(base, sizeof(base), w)) path_join(out, cap, base, sub);
    }
    CoTaskMemFree(w);
}

// Absolute form of a user-given path (relative to the current directory), without a trailing separator.
static void full_path(const char* in, char* out, u32 cap) {
    wchar_t win[PATH_CAP], wout[PATH_CAP];
    out[0] = 0;
    if (!wide_from_utf8_trunc(win, PATH_CAP, in)) return;
    const DWORD n = GetFullPathNameW(win, PATH_CAP, wout, nullptr);
    if (n == 0 || n >= PATH_CAP) return;
    utf8_from_wide_trunc(out, cap, wout);
    u32 len = (u32)strlen(out);
    while (len > 3 && (out[len - 1] == '\\' || out[len - 1] == '/')) out[--len] = 0;
}

static void exe_dir(char* out, u32 cap) {
    wchar_t w[PATH_CAP];
    out[0] = 0;
    const DWORD n = GetModuleFileNameW(nullptr, w, PATH_CAP);
    if (n == 0 || n >= PATH_CAP) return;
    char exe[PATH_CAP];
    utf8_from_wide_trunc(exe, sizeof(exe), w);
    path_dir_of(out, cap, exe);
}

void paths_init(const char* data_dir, const char* ini_path, bool ini_none) {
    PathsState* s = &s_paths;
    *s = {};
    s->inited = true;
    s->ini_none = ini_none;
    str_copy(s->cred_prefix, sizeof(s->cred_prefix), "multi-acc-ade/");
    if (data_dir && data_dir[0]) full_path(data_dir, s->data_dir, PATH_CAP);
    if (s->data_dir[0]) {
        s->scratch = true;
        str_copy(s->config_dir, PATH_CAP, s->data_dir);
        char lower[PATH_CAP];
        str_copy(lower, sizeof(lower), s->data_dir);
        for (char* p = lower; *p; ++p)
            if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
        const u64 h = hash_fnv1a64(lower, (u32)strlen(lower));
        snprintf(s->cred_prefix, sizeof(s->cred_prefix), "multi-acc-ade-scratch/%08x/", (u32)(h ^ (h >> 32)));
    } else {
        known_folder(LOCAL_APP_DATA, APP_DIR, s->data_dir, PATH_CAP);
        char dir[PATH_CAP], portable[PATH_CAP];
        exe_dir(dir, sizeof(dir));
        if (dir[0] && path_join(portable, sizeof(portable), dir, INI_NAME) && path_is_file(portable))
            str_copy(s->config_dir, PATH_CAP, dir);
        else
            known_folder(ROAMING_APP_DATA, APP_DIR, s->config_dir, PATH_CAP);
    }
    if (ini_none) return;
    if (ini_path && ini_path[0]) full_path(ini_path, s->ini_file, PATH_CAP);
    else if (s->config_dir[0]) path_join(s->ini_file, PATH_CAP, s->config_dir, INI_NAME);
}

static const PathsState* state() {
    if (!s_paths.inited) paths_init(nullptr, nullptr, false);
    return &s_paths;
}

const char* paths_config_dir() { return state()->config_dir; }
const char* paths_data_dir() { return state()->data_dir; }
const char* paths_ini_file() { return state()->ini_file; }
bool paths_ini_none() { return state()->ini_none; }
bool paths_scratch() { return state()->scratch; }
const char* paths_cred_prefix() { return state()->cred_prefix; }

static bool in_dir(const char* base, const char* name, char* out, u32 cap, bool create) {
    if (!base[0] || !path_join(out, cap, base, name)) return false;
    if (create && !dir_create_all(out)) return false;
    return true;
}

bool paths_config_file(const char* name, char* out, u32 cap) {
    dir_create_all(paths_config_dir());
    return in_dir(paths_config_dir(), name, out, cap, false);
}

bool paths_data_file(const char* name, char* out, u32 cap) {
    dir_create_all(paths_data_dir());
    return in_dir(paths_data_dir(), name, out, cap, false);
}

static bool sub_dir(const char* group, const char* id, char* out, u32 cap) {
    if (cap) out[0] = 0;
    char dir[PATH_CAP];
    if (!path_id_ok(id) || !in_dir(paths_data_dir(), group, dir, sizeof(dir), false)) return false;
    return in_dir(dir, id, out, cap, true);
}

bool paths_sessions_dir(const char* project_id, char* out, u32 cap) { return sub_dir("sessions", project_id, out, cap); }
bool paths_checkpoints_dir(const char* session_id, char* out, u32 cap) { return sub_dir("checkpoints", session_id, out, cap); }

bool paths_harness_dir(u32 account_id, char* out, u32 cap) {
    char id[16];
    snprintf(id, sizeof(id), "%u", account_id);
    return account_id && sub_dir("harness", id, out, cap);
}

bool paths_tools_dir(char* out, u32 cap) { return in_dir(paths_data_dir(), "tools", out, cap, true); }
bool paths_chats_dir(char* out, u32 cap) { return in_dir(paths_data_dir(), "chats", out, cap, false); }

bool paths_dev_build() {
    static i8 dev = -1;
    if (dev < 0) {
        char dir[PATH_CAP], cache[PATH_CAP];
        exe_dir(dir, sizeof(dir));
        dev = dir[0] && path_join(cache, sizeof(cache), dir, "CMakeCache.txt") && path_is_file(cache) ? 1 : 0;
    }
    return dev == 1;
}

bool paths_browser_dir(char* out, u32 cap) {
    return in_dir(paths_data_dir(), paths_dev_build() ? "browser-dev" : "browser", out, cap, false);
}

bool path_runs_when_opened(const char* path) {
    if (!path || !path[0]) return true;
    // "x.bat." / "x.bat " resolve to x.bat; "file.txt:s.exe" is an alternate data stream.
    u32 n = (u32)strlen(path);
    while (n && (path[n - 1] == '.' || path[n - 1] == ' ')) --n;
    u32 name = n;
    while (name && path[name - 1] != '\\' && path[name - 1] != '/') --name;
    for (u32 i = name; i < n; ++i)
        if (path[i] == ':') return true;
    u32 dot = n;
    while (dot > name && path[dot - 1] != '.') --dot;
    if (dot == name) return false;          // no extension: Windows asks which program to use
    char ext[24];
    const u32 len = n - dot;
    if (len >= sizeof(ext)) return false;
    memcpy(ext, path + dot, len);
    ext[len] = 0;
    // Programs, scripts with an interpreter that runs them on "open", shortcuts / links (they run or point
    // anywhere) and installers, setting / registry / help formats that execute or reach the network.
    static const char* const RUNS[] = {
        "exe", "com", "bat", "cmd", "scr", "pif", "cpl", "msi", "msp", "mst", "msc", "msix", "msixbundle", "appx",
        "appxbundle", "appinstaller", "application", "appref-ms", "gadget", "lnk", "url", "website", "scf", "library-ms",
        "search-ms", "searchconnector-ms", "settingcontent-ms", "hta", "js", "jse", "vbs", "vbe", "wsf", "wsh", "ws",
        "wsc", "sct", "ps1", "psm1", "psd1", "ps1xml", "psc1", "py", "pyw", "pyz", "pyzw", "pyc", "pyo", "pl", "rb",
        "php", "jar", "reg", "inf", "chm", "hlp", "diagcab", "themepack", "theme", "deskthemepack", "xll", "xbap",
        "vsix", "vsto", "jnlp", "sh", "ade", "adp", "mde", "mda", "accde", "crt", "cer", "der", "iqy", "slk", "rdp",
        "lua", "tcl", "dll", "sys", "drv", "ocx", "ax",
    };
    for (const char* e : RUNS)
        if (str_ieq(ext, e)) return true;
    return false;
}
