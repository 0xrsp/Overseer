// Test runner: runs every registered test (in registration order) whose label contains the filter.
#include "zc/str.h"
#include "acct/accounts.h"
#include "test.h"
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u32 g_checks, g_failures;
bool g_verbose;

static TestReg* s_head;
static TestReg* s_tail;
static const char* s_current = "";

void test_register(TestReg* r) {
    r->next = nullptr;
    if (s_tail) s_tail->next = r;
    else s_head = r;
    s_tail = r;
}

void check_failed(const char* file, int line, const char* fmt, ...) {
    ++g_failures;
    const char* base = strrchr(file, '\\');
    if (!base) base = strrchr(file, '/');
    base = base ? base + 1 : file;
    fprintf(stderr, "FAIL [%s] %s:%d: ", s_current, base, line);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

// Deletes the folder tree in `path` (a "\\?\" path, `len` chars, buffer of `cap`; long paths fine). Best effort;
// links are removed, never followed. `path` is restored on return.
static void remove_tree_at(wchar_t* path, size_t len, size_t cap) {
    if (len + 3 >= cap) return;
    wcscpy_s(path + len, cap - len, L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(path, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            const size_t n = wcslen(fd.cFileName);
            if (len + 1 + n + 3 >= cap) continue;
            path[len] = L'\\';
            wcscpy_s(path + len + 1, cap - len - 1, fd.cFileName);
            SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) remove_tree_at(path, len + 1 + n, cap);
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(path);
            else DeleteFileW(path);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    path[len] = 0;
    RemoveDirectoryW(path);
}

static void remove_tree(const wchar_t* dir) {
    constexpr size_t CAP = 32768;
    wchar_t* path = (wchar_t*)malloc(CAP * sizeof(wchar_t));
    if (!path) return;
    if (swprintf(path, CAP, L"\\\\?\\%s", dir) > 0) remove_tree_at(path, wcslen(path), CAP);
    free(path);
}

static wchar_t s_temp_dir[MAX_PATH];

const wchar_t* test_temp_path(const wchar_t* name, wchar_t* buf, u32 cap) {
    wchar_t* dir = s_temp_dir;
    if (!dir[0]) {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        swprintf(dir, MAX_PATH, L"%sade-tests-%lu", tmp, GetCurrentProcessId());
        // A folder of an earlier run whose process had the same id (ids are reused): its files (e.g. a written
        // a.txt) must not leak into this run's checks.
        remove_tree(dir);
        CreateDirectoryW(dir, nullptr);
    }
    swprintf(buf, cap, L"%s\\%s", dir, name);
    return buf;
}

const char* test_temp_path8(const char* name, char* buf, u32 cap) {
    wchar_t wname[MAX_PATH], wpath[MAX_PATH];
    wide_from_utf8_trunc(wname, MAX_PATH, name);
    test_temp_path(wname, wpath, MAX_PATH);
    utf8_from_wide_trunc(buf, cap, wpath);
    return buf;
}

const char* test_cred_prefix() {
    static char prefix[64];
    if (!prefix[0]) snprintf(prefix, sizeof(prefix), "multi-acc-ade-test/%lu/", GetCurrentProcessId());
    return prefix;
}

const wchar_t* test_gui_exe() {
#ifdef ADE_GUI_EXE
    static wchar_t exe[MAX_PATH];
    if (!exe[0]) MultiByteToWideChar(CP_UTF8, 0, ADE_GUI_EXE, -1, exe, MAX_PATH);
    return exe;
#else
    return L"Overseer.exe";
#endif
}

const char* test_data_path(const char* name, char* buf, u32 cap) {
#ifdef ADE_TEST_DATA
    snprintf(buf, cap, "%s/%s", ADE_TEST_DATA, name);
#else
    snprintf(buf, cap, "tests/data/%s", name);
#endif
    return buf;
}

char* test_read_file(const char* path8, u32* len) {
    wchar_t w[MAX_PATH];
    wide_from_utf8_trunc(w, MAX_PATH, path8);
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER size;
    char* buf = nullptr;
    DWORD got = 0;
    if (GetFileSizeEx(h, &size) && size.QuadPart < 256 * 1024 * 1024 && (buf = (char*)malloc((size_t)size.QuadPart + 1)) &&
        ReadFile(h, buf, (DWORD)size.QuadPart, &got, nullptr) && got == (DWORD)size.QuadPart) {
        buf[got] = 0;
        if (len) *len = got;
    } else {
        free(buf);
        buf = nullptr;
    }
    CloseHandle(h);
    return buf;
}

// "multi-acc-ade-test/<pid>/..." of a run that has ended (Credential Manager can drop a delete made while another
// process writes, so a run's own clean-up isn't always complete).
static bool cred_of_dead_run(const char* target, void*) {
    const u32 pid = (u32)strtoul(target + strlen("multi-acc-ade-test/"), nullptr, 10);
    if (!pid) return true;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_INVALID_PARAMETER;      // no such process
    DWORD code = 0;
    const bool dead = GetExitCodeProcess(h, &code) && code != STILL_ACTIVE;
    CloseHandle(h);
    return dead;
}

static bool contains_ci(const char* s, const char* sub) {
    const size_t n = strlen(sub);
    for (; *s; ++s)
        if (_strnicmp(s, sub, n) == 0) return true;
    return n == 0;
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    // Harness children inherit our environment (on purpose: a vendor-login account runs the user's normal CLI
    // setup). When the tests run inside an agent session these are set to that session's account and would leak
    // into the fake agents' reports.
    SetEnvironmentVariableA("CLAUDE_CONFIG_DIR", nullptr);
    SetEnvironmentVariableA("CODEX_HOME", nullptr);
    SetEnvironmentVariableA("CODEX_CONFIG", nullptr);
    const char* filter = "";
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) g_verbose = true;
        else filter = argv[i];
    }
    acct_secret_purge("multi-acc-ade-test/", cred_of_dead_run);
    u32 run = 0, failed_tests = 0;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    for (TestReg* r = s_head; r; r = r->next) {
        if (!contains_ci(r->name, filter)) continue;
        s_current = r->name;
        const u32 before = g_failures;
        QueryPerformanceCounter(&t0);
        r->fn();
        QueryPerformanceCounter(&t1);
        ++run;
        const bool ok = g_failures == before;
        if (!ok) ++failed_tests;
        if (g_verbose || !ok)
            printf("%s %-50s %7.1f ms\n", ok ? "ok  " : "FAIL", r->name, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart);
    }
    printf("%u tests, %u checks, %u failures (%u tests failed)\n", run, g_checks, g_failures, failed_tests);
    if (!g_failures && s_temp_dir[0]) remove_tree(s_temp_dir);       // kept after a failure for a look
    acct_secret_purge(test_cred_prefix());
    return g_failures ? 1 : 0;
}
