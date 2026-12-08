// Session files (session_store.h).
#include "project/session_store.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/paths.h"
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 HEADER_READ_MAX = 64 * 1024;      // listing reads this much of each file for the header line
constexpr u32 SESSIONS_LIST_MAX = 100000;
}  // namespace

void session_new_id(char out[SESSION_ID_CAP]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    u8 rnd[3] = {};
    if (BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        const u64 x = GetTickCount64() ^ ((u64)GetCurrentProcessId() << 20);
        rnd[0] = (u8)x, rnd[1] = (u8)(x >> 8), rnd[2] = (u8)(x >> 16);
    }
    snprintf(out, SESSION_ID_CAP, "%04u%02u%02u-%02u%02u%02u-%02x%02x%02x", st.wYear, st.wMonth, st.wDay, st.wHour,
             st.wMinute, st.wSecond, rnd[0], rnd[1], rnd[2]);
}

bool session_path(const char* project, const char* id, char* out, u32 cap) {
    char dir[PATH_CAP], name[SESSION_ID_CAP + 8];
    if (cap) out[0] = 0;
    if (!path_id_ok(id) || !paths_sessions_dir(project, dir, sizeof(dir))) return false;
    snprintf(name, sizeof(name), "%s.jsonl", id);
    return path_join(out, cap, dir, name);
}

bool session_create(SessionHeader* h) {
    if (!h->id[0]) session_new_id(h->id);
    if (!h->created_ms) h->created_ms = tr_now_ms();
    char path[PATH_CAP];
    if (!session_path(h->project, h->id, path, sizeof(path)) || path_is_file(path)) return false;
    Vec<char> text = {};
    session_write_header(&text, h);
    const bool ok = text.count && file_write_atomic(path, text.data, text.count);
    vec_free(&text);
    return ok;
}

bool session_append(const SessionHeader* h, const Transcript* t, u32 msg) {
    char path[PATH_CAP];
    if (msg >= t->msgs.count || !session_path(h->project, h->id, path, sizeof(path))) return false;
    Vec<char> line = {};
    session_write_msg(&line, t, msg);
    const bool ok = line.count && line.count <= SESSION_LINE_MAX && file_append_line(path, line.data, line.count, true);
    vec_free(&line);
    return ok;
}

bool session_load(const char* project, const char* id, SessionHeader* h, Transcript* t) {
    tr_free(t);
    char path[PATH_CAP];
    if (!session_path(project, id, path, sizeof(path))) return false;
    u32 len = 0;
    char* text = file_read_all(path, SESSION_FILE_MAX, &len);
    if (!text) return false;
    const bool ok = session_parse(text, len, h, t);
    free(text);
    if (ok) {
        // The file name is the authority for where the session lives.
        str_copy(h->id, sizeof(h->id), id);
        str_copy(h->project, sizeof(h->project), project);
        file_mtime_ms(path, &h->mtime_ms);
    }
    return ok;
}

bool session_rewrite(const SessionHeader* h, const Transcript* t, u32 keep) {
    char path[PATH_CAP];
    if (!session_path(h->project, h->id, path, sizeof(path))) return false;
    Vec<char> text = {};
    session_write_header(&text, h);
    for (u32 i = 0; i < keep && i < t->msgs.count; ++i) session_write_msg(&text, t, i);
    const bool ok = text.count && file_write_atomic(path, text.data, text.count);
    vec_free(&text);
    return ok;
}

// Rewrites only the header line: a new title (null = keep) and / or flags (< 0 = keep). A flags-only change keeps
// the file time: the lists sort by it as the last activity, and pinning / archiving isn't activity.
static bool update_header(const char* project, const char* id, const char* title, int flags) {
    char path[PATH_CAP];
    if (!session_path(project, id, path, sizeof(path))) return false;
    u64 mtime = 0;
    const bool keep_time = !title && file_mtime_ms(path, &mtime) && mtime;
    u32 len = 0;
    char* text = file_read_all(path, SESSION_FILE_MAX, &len);
    if (!text) return false;
    const char* nl = (const char*)memchr(text, '\n', len);
    const u32 head = nl ? (u32)(nl - text) : len;
    SessionHeader h;
    bool ok = session_parse_header(text, head && text[head - 1] == '\r' ? head - 1 : head, &h);
    if (ok) {
        if (title) str_copy(h.title, sizeof(h.title), title);
        if (flags >= 0) h.flags = (u8)flags;
        str_copy(h.id, sizeof(h.id), id);
        str_copy(h.project, sizeof(h.project), project);
        Vec<char> out = {};
        session_write_header(&out, &h);
        if (nl) buf_append(&out, nl + 1, len - head - 1);
        ok = out.count && file_write_atomic(path, out.data, out.count);
        if (ok && keep_time) file_set_mtime_ms(path, mtime);
        vec_free(&out);
    }
    free(text);
    return ok;
}

bool session_set_title(const char* project, const char* id, const char* title) { return update_header(project, id, title ? title : "", -1); }
bool session_set_flags(const char* project, const char* id, u8 flags) { return update_header(project, id, nullptr, flags); }

static int cmp_newest(const void* a, const void* b) {
    const SessionHeader* x = (const SessionHeader*)a;
    const SessionHeader* y = (const SessionHeader*)b;
    if (x->mtime_ms != y->mtime_ms) return x->mtime_ms > y->mtime_ms ? -1 : 1;
    return strcmp(y->id, x->id);
}

bool session_list(const char* project, Vec<SessionHeader>* out) {
    out->count = 0;
    char dir[PATH_CAP], pattern[PATH_CAP];
    wchar_t wpattern[PATH_CAP];
    if (!paths_sessions_dir(project, dir, sizeof(dir)) || !path_join(pattern, sizeof(pattern), dir, "*.jsonl") ||
        !wide_from_utf8_trunc(wpattern, PATH_CAP, pattern))
        return false;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(wpattern, &fd);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    char* head = (char*)malloc(HEADER_READ_MAX);
    do {
        if (!head || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || out->count >= SESSIONS_LIST_MAX) continue;
        char name[PATH_CAP], id[SESSION_ID_CAP], path[PATH_CAP];
        utf8_from_wide_trunc(name, sizeof(name), fd.cFileName);
        const u32 n = (u32)strlen(name);
        if (n <= 6 || n - 6 >= sizeof(id) || strcmp(name + n - 6, ".jsonl")) continue;
        memcpy(id, name, n - 6);
        id[n - 6] = 0;
        if (!path_id_ok(id) || !path_join(path, sizeof(path), dir, name)) continue;
        const u32 got = file_read_head(path, head, HEADER_READ_MAX);
        if (got == ~0u) continue;
        const char* nl = (const char*)memchr(head, '\n', got);
        u32 line = nl ? (u32)(nl - head) : got;
        if (line && head[line - 1] == '\r') --line;
        SessionHeader h;
        if (!session_parse_header(head, line, &h)) continue;
        str_copy(h.id, sizeof(h.id), id);
        str_copy(h.project, sizeof(h.project), project);
        const u64 ft = ((u64)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        h.mtime_ms = ft >= 116444736000000000ull ? (ft - 116444736000000000ull) / 10000 : 0;
        h.file_size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        vec_push(out, h);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    free(head);
    if (out->count) qsort(out->data, out->count, sizeof(SessionHeader), cmp_newest);
    return head != nullptr;
}

bool session_move(const char* from, const char* to, const char* id) {
    char src[PATH_CAP], dst[PATH_CAP];
    wchar_t wsrc[PATH_CAP], wdst[PATH_CAP];
    if (!strcmp(from, to) || !session_path(from, id, src, sizeof(src)) || !session_path(to, id, dst, sizeof(dst)) ||
        !wide_from_utf8_trunc(wsrc, PATH_CAP, src) || !wide_from_utf8_trunc(wdst, PATH_CAP, dst))
        return false;
    // Never over an existing file. A file just written may be held a moment by a scanner: a few short retries.
    for (u32 attempt = 0; !MoveFileExW(wsrc, wdst, 0); ++attempt) {
        const DWORD e = GetLastError();
        if (attempt >= 4 || (e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION && e != ERROR_ACCESS_DENIED)) return false;
        Sleep(50);
    }
    if (update_header(to, id, nullptr, -1)) return true;    // the header's project follows (file time kept)
    MoveFileExW(wdst, wsrc, 0);
    return false;
}

bool session_delete(const char* project, const char* id) {
    char path[PATH_CAP];
    return session_path(project, id, path, sizeof(path)) && file_delete(path);
}
