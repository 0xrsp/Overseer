// Detection of the optional built-in shells: Git for Windows and PowerShell 7.
#include "zc/str.h"
#include "shell/shells.h"
#include <windows.h>
#include <stdlib.h>
#include <wchar.h>

namespace {
constexpr u32 WPATH_MAX = 1024;
}  // namespace

static bool file_exists_w(const wchar_t* path) {
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// <git>\bin\bash.exe when it exists.
static bool git_bash_in(const wchar_t* git_dir, char* out, u32 cap) {
    if (!git_dir[0]) return false;
    wchar_t bash[WPATH_MAX];
    const size_t n = wcslen(git_dir);
    const wchar_t* sep = n && (git_dir[n - 1] == L'\\' || git_dir[n - 1] == L'/') ? L"" : L"\\";
    if (_snwprintf_s(bash, WPATH_MAX, _TRUNCATE, L"%s%sbin\\bash.exe", git_dir, sep) < 0) return false;
    if (!file_exists_w(bash)) return false;
    return utf8_from_wide_trunc(out, cap, bash) > 0;
}

static bool git_bash_from_registry(HKEY root, char* out, u32 cap) {
    wchar_t dir[WPATH_MAX];
    DWORD size = sizeof(dir);
    if (RegGetValueW(root, L"SOFTWARE\\GitForWindows", L"InstallPath", RRF_RT_REG_SZ, nullptr, dir, &size) != ERROR_SUCCESS)
        return false;
    dir[WPATH_MAX - 1] = 0;
    return git_bash_in(dir, out, cap);
}

static bool git_bash_from_env(const wchar_t* var, const wchar_t* sub, char* out, u32 cap) {
    wchar_t base[WPATH_MAX], dir[WPATH_MAX];
    const DWORD n = GetEnvironmentVariableW(var, base, WPATH_MAX);
    if (n == 0 || n >= WPATH_MAX) return false;
    if (_snwprintf_s(dir, WPATH_MAX, _TRUNCATE, L"%s\\%s", base, sub) < 0) return false;
    return git_bash_in(dir, out, cap);
}

bool shell_find_git_bash(char* out, u32 cap) {
    if (cap) out[0] = 0;
    return git_bash_from_registry(HKEY_LOCAL_MACHINE, out, cap) || git_bash_from_registry(HKEY_CURRENT_USER, out, cap) ||
           git_bash_from_env(L"ProgramFiles", L"Git", out, cap) || git_bash_from_env(L"ProgramW6432", L"Git", out, cap) ||
           git_bash_from_env(L"LocalAppData", L"Programs\\Git", out, cap);
}

// Version directories under %ProgramFiles%\PowerShell: "7", "7-preview", "6". Higher major wins; on a tie a
// release beats a preview.
static i32 pwsh_dir_rank(const wchar_t* name) {
    i32 major = 0, digits = 0;
    for (; *name >= L'0' && *name <= L'9' && digits < 6; ++name, ++digits) major = major * 10 + (*name - L'0');
    if (!digits) return -1;
    return major * 2 + (*name == 0 ? 1 : 0);
}

static bool pwsh_in_program_files(char* out, u32 cap) {
    wchar_t base[WPATH_MAX], pattern[WPATH_MAX], best[WPATH_MAX] = {};
    const DWORD n = GetEnvironmentVariableW(L"ProgramFiles", base, WPATH_MAX);
    if (n == 0 || n >= WPATH_MAX) return false;
    if (_snwprintf_s(pattern, WPATH_MAX, _TRUNCATE, L"%s\\PowerShell\\*", base) < 0) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchLimitToDirectories, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    i32 best_rank = -1;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const i32 rank = pwsh_dir_rank(fd.cFileName);
        if (rank <= best_rank) continue;
        wchar_t exe[WPATH_MAX];
        if (_snwprintf_s(exe, WPATH_MAX, _TRUNCATE, L"%s\\PowerShell\\%s\\pwsh.exe", base, fd.cFileName) < 0) continue;
        if (!file_exists_w(exe)) continue;
        best_rank = rank;
        wcsncpy_s(best, exe, _TRUNCATE);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best_rank >= 0 && utf8_from_wide_trunc(out, cap, best) > 0;
}

// Only the PATH directories (not the exe's or the current directory, which SearchPathW would also try by default).
static bool pwsh_on_path(char* out, u32 cap) {
    constexpr u32 ENV_MAX = 32767;
    wchar_t* path = (wchar_t*)malloc(ENV_MAX * sizeof(wchar_t));
    if (!path) return false;
    bool ok = false;
    const DWORD n = GetEnvironmentVariableW(L"PATH", path, ENV_MAX);
    if (n > 0 && n < ENV_MAX) {
        wchar_t found[WPATH_MAX];
        const DWORD m = SearchPathW(path, L"pwsh.exe", nullptr, WPATH_MAX, found, nullptr);
        ok = m > 0 && m < WPATH_MAX && utf8_from_wide_trunc(out, cap, found) > 0;
    }
    free(path);
    return ok;
}

bool shell_find_pwsh(char* out, u32 cap) {
    if (cap) out[0] = 0;
    return pwsh_in_program_files(out, cap) || pwsh_on_path(out, cap);
}
