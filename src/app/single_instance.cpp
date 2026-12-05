// Single instance per data folder: a named file mapping keyed by the data folder holds the owner's main window.
// A second launch finds it, activates that window and exits before it creates its own window or touches any state.
#include "app/single_instance.h"
#include "config/file_io.h"
#include "zc/str.h"
#include "zc/types.h"
#include "project/paths.h"
#include <windows.h>
#include <restartmanager.h>
#include <stdio.h>
#include <string.h>

namespace {
struct InstanceShared { volatile LONG64 hwnd; };
}  // namespace

static HANDLE s_map;
static InstanceShared* s_shared;

static void mapping_name(wchar_t* out, u32 cap) {
    char lower[PATH_CAP];
    str_copy(lower, sizeof(lower), paths_data_dir());
    u32 n = (u32)strlen(lower);
    while (n > 3 && (lower[n - 1] == '\\' || lower[n - 1] == '/')) lower[--n] = 0;
    for (char* p = lower; *p; ++p) {
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
        else if (*p == '/') *p = '\\';
    }
    // Dev builds take their own slot (paths_dev_build): one may run beside an installed Overseer.
    _snwprintf_s(out, cap, _TRUNCATE, L"Local\\Overseer-instance-%s%016llx", paths_dev_build() ? L"dev-" : L"",
                 (unsigned long long)hash_fnv1a64(lower, n));
}

// Opens or creates the mapping; *existed: another process holds it.
static bool open_mapping(const wchar_t* name, bool* existed) {
    s_map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(InstanceShared), name);
    if (!s_map) return false;
    *existed = GetLastError() == ERROR_ALREADY_EXISTS;
    s_shared = (InstanceShared*)MapViewOfFile(s_map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(InstanceShared));
    if (!s_shared) {
        CloseHandle(s_map);
        s_map = nullptr;
        return false;
    }
    return true;
}

static void close_mapping() {
    if (s_shared) UnmapViewOfFile(s_shared);
    if (s_map) CloseHandle(s_map);
    s_shared = nullptr;
    s_map = nullptr;
}

unsigned instance_show_message() {
    static UINT s_msg;
    if (!s_msg) s_msg = RegisterWindowMessageW(L"Overseer-show-window");
    return s_msg;
}

void instance_activate(void* hwnd) {
    HWND h = (HWND)hwnd;
    if (!h || !IsWindow(h)) return;
    if (!IsWindowVisible(h)) {      // in the tray: it shows itself (and removes its icon); we may hand it the foreground
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        AllowSetForegroundWindow(pid);
        PostMessageW(h, instance_show_message(), 0, 0);
        return;
    }
    if (IsIconic(h)) ShowWindowAsync(h, SW_RESTORE);
    SetForegroundWindow(h);
}

// Chromium's profile lock (lockfile in paths_browser_dir) held by another process: an Overseer that predates the
// mapping, or one that reached this data folder through another spelling of its path. Its CEF would answer our
// cef_initialize by opening a stock Chrome window (builds without on_relaunch), so find its main window here
// instead. Null: no such process.
static HWND browser_lock_owner_window() {
    char dir[PATH_CAP], lock8[PATH_CAP];
    wchar_t lock[PATH_CAP];
    if (!paths_browser_dir(dir, sizeof(dir)) || !path_join(lock8, sizeof(lock8), dir, "lockfile") ||
        !wide_from_utf8_trunc(lock, PATH_CAP, lock8))
        return nullptr;
    HANDLE f = CreateFileW(lock, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        CloseHandle(f);
        return nullptr;
    }
    if (GetLastError() != ERROR_SHARING_VIOLATION) return nullptr;
    DWORD session = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1] = {};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return nullptr;
    HWND found = nullptr;
    LPCWSTR files[] = { lock };
    RM_PROCESS_INFO procs[8];
    UINT needed = 0, count = ARRAY_COUNT(procs);
    DWORD reasons = 0;
    if (RmRegisterResources(session, 1, files, 0, nullptr, 0, nullptr) == ERROR_SUCCESS &&
        RmGetList(session, &needed, &count, procs, &reasons) == ERROR_SUCCESS) {
        for (UINT i = 0; i < count && !found; ++i) {
            const DWORD pid = procs[i].Process.dwProcessId;
            for (HWND w = FindWindowExW(nullptr, nullptr, L"multi-acc-ade", nullptr); w; w = FindWindowExW(nullptr, w, L"multi-acc-ade", nullptr)) {
                DWORD owner = 0;
                GetWindowThreadProcessId(w, &owner);
                if (owner == pid && IsWindowVisible(w)) { found = w; break; }
            }
        }
    }
    RmEndSession(session);
    return found;
}

bool instance_claim() {
    wchar_t name[96];
    mapping_name(name, ARRAY_COUNT(name));
    // The owner may still be starting (no window yet) or shutting down (window withdrawn): wait a little for either.
    for (int tries = 0; tries < 100; ++tries) {
        bool existed = false;
        if (!open_mapping(name, &existed)) return true;        // no mapping at all: don't block the start
        if (!existed) {                                         // ours now, kept open until the process exits
            if (HWND other = browser_lock_owner_window()) {
                close_mapping();
                instance_activate(other);
                return false;
            }
            return true;
        }
        HWND other = (HWND)(intptr_t)s_shared->hwnd;
        close_mapping();
        if (other && IsWindow(other)) {
            instance_activate(other);
            return false;
        }
        Sleep(100);
    }
    return false;       // the other process never showed a window nor went away: leave it alone
}

void instance_set_window(void* hwnd) {
    if (s_shared) InterlockedExchange64(&s_shared->hwnd, (LONG64)(intptr_t)hwnd);
}
