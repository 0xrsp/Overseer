// Git Bash detection (same search order as sane-win-term's shell detection).
#include "agent/gitbash.h"
#include "zc/str.h"
#include <windows.h>
#include <wchar.h>

namespace {
constexpr u32 WPATH_MAX = 1024;
}  // namespace

// <git>\bin\bash.exe when it exists.
static bool bash_in(const wchar_t* git_dir, char* out, u32 cap) {
    if (!git_dir[0]) return false;
    wchar_t bash[WPATH_MAX];
    const size_t n = wcslen(git_dir);
    const wchar_t* sep = n && (git_dir[n - 1] == L'\\' || git_dir[n - 1] == L'/') ? L"" : L"\\";
    if (_snwprintf_s(bash, WPATH_MAX, _TRUNCATE, L"%s%sbin\\bash.exe", git_dir, sep) < 0) return false;
    const DWORD a = GetFileAttributesW(bash);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) return false;
    return utf8_from_wide_trunc(out, cap, bash) > 0;
}

static bool bash_from_registry(HKEY root, char* out, u32 cap) {
    wchar_t dir[WPATH_MAX];
    DWORD size = sizeof(dir);
    if (RegGetValueW(root, L"SOFTWARE\\GitForWindows", L"InstallPath", RRF_RT_REG_SZ, nullptr, dir, &size) != ERROR_SUCCESS)
        return false;
    dir[WPATH_MAX - 1] = 0;
    return bash_in(dir, out, cap);
}

static bool bash_from_env(const wchar_t* var, const wchar_t* sub, char* out, u32 cap) {
    wchar_t base[WPATH_MAX], dir[WPATH_MAX];
    const DWORD n = GetEnvironmentVariableW(var, base, WPATH_MAX);
    if (n == 0 || n >= WPATH_MAX) return false;
    if (_snwprintf_s(dir, WPATH_MAX, _TRUNCATE, L"%s\\%s", base, sub) < 0) return false;
    return bash_in(dir, out, cap);
}

bool gitbash_find(char* out, u32 cap) {
    if (cap) out[0] = 0;
    return bash_from_registry(HKEY_LOCAL_MACHINE, out, cap) || bash_from_registry(HKEY_CURRENT_USER, out, cap) ||
           bash_from_env(L"ProgramFiles", L"Git", out, cap) || bash_from_env(L"ProgramW6432", L"Git", out, cap) ||
           bash_from_env(L"LocalAppData", L"Programs\\Git", out, cap);
}
