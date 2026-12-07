// Worktree folder size and deletion for the cleanup (project/worktrees.h): a bounded walk that never follows
// reparse points, over one shared "\\?\" path buffer.
#include "project/worktrees.h"
#include "zc/fileio.h"
#include <windows.h>
#include <stdlib.h>
#include <wchar.h>

namespace {
constexpr u32 WALK_PATH_CAP = 32768;
constexpr u32 WALK_MAX_DEPTH = 256;

struct Walk {
    wchar_t* path;              // current directory, NUL-terminated at len
    u32 len;
    std::atomic<bool>* cancel;
    u64 bytes;
    WorktreeBytesFn on_bytes;
    void* user;
    bool remove;                // delete (else just sum sizes)
    bool ok;
};

bool cancelled(const Walk* w) { return w->cancel && w->cancel->load(); }

bool is_dot(const wchar_t* n) { return n[0] == L'.' && (!n[1] || (n[1] == L'.' && !n[2])); }

// Appends "\name" to w->path; false when it doesn't fit.
bool push_name(Walk* w, const wchar_t* name) {
    const u32 n = (u32)wcslen(name);
    if (w->len + 1 + n + 1 > WALK_PATH_CAP) return false;
    w->path[w->len] = L'\\';
    wmemcpy(w->path + w->len + 1, name, n + 1);
    w->len += 1 + n;
    return true;
}

void walk_dir(Walk* w, u32 depth) {
    if (depth > WALK_MAX_DEPTH) {
        w->ok = false;
        return;
    }
    const u32 base = w->len;
    if (!push_name(w, L"*")) {
        w->ok = false;
        return;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(w->path, FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    w->len = base;
    w->path[base] = 0;
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) w->ok = false;
        return;
    }
    do {
        if (cancelled(w) || (w->remove && !w->ok)) break;
        if (is_dot(fd.cFileName)) continue;
        const bool dir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        const bool link = fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
        if (w->remove && depth == 0 && !dir && !_wcsicmp(fd.cFileName, L".git")) continue;   // git needs it to remove
        if (!push_name(w, fd.cFileName)) {
            w->ok = false;
            continue;
        }
        if (dir && !link) {
            walk_dir(w, depth + 1);
            if (w->remove && w->ok && !cancelled(w)) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(w->path, FILE_ATTRIBUTE_NORMAL);
                if (!RemoveDirectoryW(w->path)) w->ok = false;
            }
        } else if (link) {
            // A junction / symlink: remove the link itself, never what it points at.
            if (w->remove) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(w->path, FILE_ATTRIBUTE_NORMAL);
                if (!(dir ? RemoveDirectoryW(w->path) : DeleteFileW(w->path))) w->ok = false;
            }
        } else {
            const u64 size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (w->remove) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(w->path, FILE_ATTRIBUTE_NORMAL);
                if (DeleteFileW(w->path)) {
                    w->bytes += size;
                    if (w->on_bytes) w->on_bytes(w->user, w->bytes);
                } else {
                    w->ok = false;
                }
            } else {
                w->bytes += size;
            }
        }
        w->len = base;
        w->path[base] = 0;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// Starts a walk at dir8 (a real directory, not a reparse point). False when it can't.
bool walk_begin(Walk* w, const char* dir8) {
    w->path = (wchar_t*)malloc(WALK_PATH_CAP * sizeof(wchar_t));
    if (!w->path) return false;
    if (!path_wide_long(dir8, w->path, WALK_PATH_CAP)) return false;
    w->len = (u32)wcslen(w->path);
    while (w->len > 0 && (w->path[w->len - 1] == L'\\' || w->path[w->len - 1] == L'/')) w->path[--w->len] = 0;
    const DWORD a = GetFileAttributesW(w->path);
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    w->ok = true;
    return true;
}
}  // namespace

u64 worktree_dir_size(const char* dir, std::atomic<bool>* cancel, bool* complete) {
    Walk w = {};
    w.cancel = cancel;
    bool ok = false;
    if (walk_begin(&w, dir)) {
        walk_dir(&w, 0);
        ok = !cancelled(&w);
    }
    free(w.path);
    if (complete) *complete = ok;
    return w.bytes;
}

bool worktree_delete_contents(const char* dir, std::atomic<bool>* cancel, WorktreeBytesFn on_bytes, void* user,
                              u64* bytes_deleted) {
    Walk w = {};
    w.cancel = cancel;
    w.on_bytes = on_bytes;
    w.user = user;
    w.remove = true;
    bool ok = false;
    if (walk_begin(&w, dir)) {
        walk_dir(&w, 0);
        ok = w.ok && !cancelled(&w);
    }
    free(w.path);
    if (bytes_deleted) *bytes_deleted = w.bytes;
    return ok;
}
