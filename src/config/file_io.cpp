// File helpers (file_io.h).
#include "config/file_io.h"
#include "zc/str.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

namespace {
constexpr u32 WPATH = 2048;
}

static bool widen(wchar_t* w, const char* path8) { return path8 && *path8 && wide_from_utf8_trunc(w, WPATH, path8) > 0; }

char* file_read_all(const char* path8, u64 max, u32* len) {
    if (len) *len = 0;
    wchar_t w[WPATH];
    if (!widen(w, path8)) return nullptr;
    HANDLE f = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER size = {};
    if (max > 0xFFFFFFF0u) max = 0xFFFFFFF0u;
    char* buf = nullptr;
    if (GetFileSizeEx(f, &size) && size.QuadPart >= 0 && (u64)size.QuadPart <= max) {
        const u32 n = (u32)size.QuadPart;
        buf = (char*)malloc((size_t)n + 1);
        u32 got = 0;
        while (buf && got < n) {
            DWORD chunk = 0;
            const DWORD want = n - got > (1u << 30) ? (1u << 30) : n - got;
            if (!ReadFile(f, buf + got, want, &chunk, nullptr) || !chunk) break;
            got += chunk;
        }
        if (buf) {
            buf[got] = 0;           // a file that shrank while reading: whatever was read
            if (len) *len = got;
        }
    }
    CloseHandle(f);
    return buf;
}

u32 file_read_head(const char* path8, char* out, u32 cap) {
    if (!cap) return ~0u;
    out[0] = 0;
    wchar_t w[WPATH];
    if (!widen(w, path8)) return ~0u;
    HANDLE f = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return ~0u;
    DWORD got = 0;
    const bool ok = ReadFile(f, out, cap - 1, &got, nullptr);
    CloseHandle(f);
    if (!ok) return ~0u;
    out[got] = 0;
    return got;
}

void path_dir_of(char* out, u32 cap, const char* path8) {
    str_copy(out, cap, path8);
    char* slash = nullptr;
    for (char* p = out; *p; ++p)
        if (*p == '\\' || *p == '/') slash = p;
    if (!slash) {
        if (cap) out[0] = 0;
        return;
    }
    if (slash > out && slash[-1] == ':') slash[1] = 0;      // "C:\x" → "C:\"
    else *slash = 0;
}

bool dir_create_all(const char* path8) {
    wchar_t dir[WPATH];
    if (!widen(dir, path8)) return false;
    const DWORD a = GetFileAttributesW(dir);
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    for (wchar_t* p = dir; *p; ++p) {
        if ((*p != L'\\' && *p != L'/') || p == dir || p[-1] == L':' || p[-1] == L'\\' || p[-1] == L'/') continue;
        const wchar_t keep = *p;
        *p = 0;
        CreateDirectoryW(dir, nullptr);
        *p = keep;
    }
    CreateDirectoryW(dir, nullptr);
    const DWORD b = GetFileAttributesW(dir);
    return b != INVALID_FILE_ATTRIBUTES && (b & FILE_ATTRIBUTE_DIRECTORY);
}

static void create_parent(const char* path8) {
    char dir[PATH_CAP];
    path_dir_of(dir, sizeof(dir), path8);
    if (dir[0]) dir_create_all(dir);
}

static bool write_all(HANDLE f, const void* data, u32 len) {
    const char* p = (const char*)data;
    while (len) {
        DWORD wrote = 0;
        const DWORD want = len > (1u << 30) ? (1u << 30) : len;
        if (!WriteFile(f, p, want, &wrote, nullptr) || !wrote) return false;
        p += wrote;
        len -= wrote;
    }
    return true;
}

bool file_write_atomic(const char* path8, const void* data, u32 len) {
    wchar_t w[WPATH], tmp[WPATH];
    if (!widen(w, path8)) return false;
    if (_snwprintf_s(tmp, WPATH, _TRUNCATE, L"%s.%lu.tmp", w, GetCurrentThreadId()) < 0) return false;
    create_parent(path8);
    HANDLE f = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = write_all(f, data, len) && FlushFileBuffers(f);
    CloseHandle(f);
    ok = ok && MoveFileExW(tmp, w, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(tmp);
    return ok;
}

bool file_append_line(const char* path8, const void* data, u32 len, bool flush) {
    wchar_t w[WPATH];
    if (!widen(w, path8)) return false;
    create_parent(path8);
    HANDLE f = CreateFileW(w, GENERIC_READ | FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    LARGE_INTEGER size = {}, pos = {};
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0) {
        pos.QuadPart = size.QuadPart - 1;
        char last = '\n';
        DWORD got = 0;
        if (SetFilePointerEx(f, pos, nullptr, FILE_BEGIN) && ReadFile(f, &last, 1, &got, nullptr) && got == 1 && last != '\n')
            ok = write_all(f, "\n", 1);
    }
    ok = ok && write_all(f, data, len);
    if (ok && flush) ok = FlushFileBuffers(f) != 0;
    CloseHandle(f);
    return ok;
}

bool file_delete(const char* path8) {
    wchar_t w[WPATH];
    return widen(w, path8) && DeleteFileW(w);
}

bool file_mtime_ms(const char* path8, u64* unix_ms) {
    wchar_t w[WPATH];
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!widen(w, path8) || !GetFileAttributesExW(w, GetFileExInfoStandard, &fa)) return false;
    const u64 ft = ((u64)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
    *unix_ms = ft >= 116444736000000000ull ? (ft - 116444736000000000ull) / 10000 : 0;
    return true;
}

bool file_set_mtime_ms(const char* path8, u64 unix_ms) {
    wchar_t w[WPATH];
    if (!widen(w, path8)) return false;
    HANDLE f = CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const u64 ft = unix_ms * 10000 + 116444736000000000ull;
    FILETIME t = { (DWORD)ft, (DWORD)(ft >> 32) };
    const bool ok = SetFileTime(f, nullptr, nullptr, &t) != 0;
    CloseHandle(f);
    return ok;
}

bool path_join(char* out, u32 cap, const char* dir, const char* name) {
    if (!cap) return false;
    const u32 dn = (u32)strlen(dir), nn = (u32)strlen(name);
    const bool sep = dn && dir[dn - 1] != '\\' && dir[dn - 1] != '/';
    if ((u64)dn + nn + (sep ? 1 : 0) + 1 > cap) {
        out[0] = 0;
        return false;
    }
    memmove(out, dir, dn);
    u32 n = dn;
    if (sep) out[n++] = '\\';
    memcpy(out + n, name, nn);
    out[n + nn] = 0;
    return true;
}
