// Project-less chats (project/chats.h): the reserved id, scratch folders and their guarded delete, turn context.
#include "project/chats.h"
#include "agent/session.h"
#include "zc/str.h"
#include "project/paths.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool chats_is(const char* project_id) { return project_id && !strcmp(project_id, CHATS_ID); }

bool chats_scratch_path(const char* chats_dir, const char* session_id, char* out, u32 cap) {
    if (cap) out[0] = 0;
    if (!chats_dir || !chats_dir[0] || !path_id_ok(session_id)) return false;
    return path_join(out, cap, chats_dir, session_id);
}

static bool ascii_ieq_n(const char* a, const char* b, u32 n) {
    for (u32 i = 0; i < n; ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return false;
    }
    return true;
}

bool chats_scratch_path_ok(const char* chats_dir, const char* path) {
    if (!chats_dir || !path) return false;
    const u32 n = (u32)strlen(chats_dir);
    // Absolute ("X:\…" or a UNC "\\server\…"), no forward slashes, last component "chats", no "." / ".." parts.
    const bool drive = n >= 3 && chats_dir[1] == ':' && chats_dir[2] == '\\';
    const bool unc = n >= 3 && chats_dir[0] == '\\' && chats_dir[1] == '\\' && chats_dir[2] != '?' && chats_dir[2] != '.';
    if ((!drive && !unc) || strchr(chats_dir, '/') || strstr(chats_dir, "\\.\\") || strstr(chats_dir, "\\..\\")) return false;
    if (n < 6 || chats_dir[n - 6] != '\\' || !ascii_ieq_n(chats_dir + n - 5, "chats", 5)) return false;
    if (strlen(path) <= n + 1 || !ascii_ieq_n(path, chats_dir, n) || path[n] != '\\') return false;
    return path_id_ok(path + n + 1);        // one component: path_id_ok allows no separators and no leading '.'
}

void chats_instructions(const char*, char* out, u32 cap) {
    // Kept session-independent (the scratch folder path goes in env_info_dynamic / ACP cwd) so project-less chats
    // share the cached system prompt prefix.
    snprintf(out, cap,
             "This conversation isn't tied to a project. Your working folder is a private scratch folder for this chat; "
             "ask the user for paths if they want you to work on their files.");
}

void chats_turn_context(TurnContext* ctx, const char* folder, char* instr, u32 instr_cap) {
    chats_instructions(folder, instr, instr_cap);
    ctx->root = folder;
    ctx->extra_roots = nullptr;
    ctx->extra_root_count = 0;
    ctx->project_instructions = instr;
    ctx->read_agents_md = ctx->read_claude_md = ctx->read_gemini_md = false;
    ctx->use_worktrees = false;
}

bool chats_scratch_dir(const char* session_id, bool create, char* out, u32 cap) {
    char base[PATH_CAP];
    if (!paths_chats_dir(base, sizeof(base)) || !chats_scratch_path(base, session_id, out, cap)) return false;
    return !create || dir_create_all(out);
}

// ---- delete ----------------------------------------------------------------------------------------------

namespace {
constexpr u32 TREE_PATH_CAP = 32768;        // wide chars, "\\?\" long-path form
constexpr u32 TREE_DEPTH_MAX = 96;
}  // namespace

// Deletes everything below path[0..len) (one shared buffer, extended and cut back in place) and then the folder.
// Sub-folders are entered only when they aren't reparse points; links are removed as links.
static bool delete_tree(wchar_t* path, u32 len, u32 depth) {
    if (depth > TREE_DEPTH_MAX || len + 3 >= TREE_PATH_CAP) return false;
    // Held open without FILE_SHARE_DELETE while its entries go: the folder can't be renamed away and replaced by a
    // junction between the check below and the listing (a process still running in it could try).
    HANDLE dir = CreateFileW(path, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (dir == INVALID_HANDLE_VALUE) return false;
    FILE_BASIC_INFO bi = {};
    if (!GetFileInformationByHandleEx(dir, FileBasicInfo, &bi, sizeof(bi)) || (bi.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(dir);
        return RemoveDirectoryW(path) != 0;     // became a link since it was listed: the link only
    }
    wcscpy_s(path + len, TREE_PATH_CAP - len, L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(path, FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    path[len] = 0;
    bool ok = true;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            const u32 n = (u32)wcslen(fd.cFileName);
            if (len + 1 + n >= TREE_PATH_CAP) {
                ok = false;
                continue;
            }
            path[len] = L'\\';
            memcpy(path + len + 1, fd.cFileName, (n + 1) * sizeof(wchar_t));
            const DWORD a = fd.dwFileAttributes;
            if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, a & ~FILE_ATTRIBUTE_READONLY);
            if ((a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT)) ok &= delete_tree(path, len + 1 + n, depth + 1);
            else if (a & FILE_ATTRIBUTE_DIRECTORY) ok &= RemoveDirectoryW(path) != 0;      // junction / dir symlink: the link only
            else ok &= DeleteFileW(path) != 0;                                               // files and file symlinks
            path[len] = 0;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    CloseHandle(dir);
    return RemoveDirectoryW(path) != 0 && ok;
}

bool chats_scratch_delete(const char* session_id) {
    char base[PATH_CAP], dir[PATH_CAP];
    if (!paths_chats_dir(base, sizeof(base)) || !chats_scratch_path(base, session_id, dir, sizeof(dir)) || !chats_scratch_path_ok(base, dir))
        return false;
    wchar_t* w = (wchar_t*)malloc(TREE_PATH_CAP * sizeof(wchar_t));
    if (!w) return false;
    // Long-path form so deep trees (node_modules) can go too: \\?\X:\… or \\?\UNC\server\….
    const bool unc = dir[0] == '\\' && dir[1] == '\\';
    const wchar_t* prefix = unc ? L"\\\\?\\UNC" : L"\\\\?\\";
    const u32 pn = (u32)wcslen(prefix);
    wcscpy_s(w, TREE_PATH_CAP, prefix);
    const char* src = unc ? dir + 1 : dir;
    const int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, nullptr, 0);     // never a cut path
    bool ok = need > 1 && (u32)need < TREE_PATH_CAP - pn && wide_from_utf8_trunc(w + pn, TREE_PATH_CAP - pn, src) == (u32)need - 1;
    if (ok) {
        const DWORD a = GetFileAttributesW(w);
        if (a == INVALID_FILE_ATTRIBUTES) ok = GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
        else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) ok = false;                           // not ours: leave it
        else if (a & FILE_ATTRIBUTE_REPARSE_POINT) ok = RemoveDirectoryW(w) != 0;      // the folder itself is a link
        else ok = delete_tree(w, (u32)wcslen(w), 0);
    }
    free(w);
    return ok;
}
