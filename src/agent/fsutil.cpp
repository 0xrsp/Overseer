// File system helpers (see fsutil.h).
#include "agent/fsutil.h"
#include "core/json.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>

namespace {
constexpr u32 WCAP = PATH_CAP + 16;
}  // namespace

bool fs_wide(const char* path8, wchar_t* out, u32 cap) {
    if (!path8 || !*path8 || cap < 16) return false;
    u32 n;
    if (path8[0] == '\\' && path8[1] == '\\') {
        wcscpy_s(out, cap, L"\\\\?\\UNC\\");
        n = wide_from_utf8_trunc(out + 8, cap - 8, path8 + 2);
    } else {
        wcscpy_s(out, cap, L"\\\\?\\");
        n = wide_from_utf8_trunc(out + 4, cap - 4, path8);
    }
    return n > 0 && n + 9 < cap;
}

void fs_error(char* err, u32 cap, const char* what, u32 code) {
    const char* msg = nullptr;
    switch (code) {
    case ERROR_FILE_NOT_FOUND: msg = "file not found"; break;
    case ERROR_PATH_NOT_FOUND: msg = "path not found"; break;
    case ERROR_ACCESS_DENIED: msg = "access denied"; break;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: msg = "the file is in use by another process"; break;
    case ERROR_DISK_FULL: msg = "disk full"; break;
    case ERROR_FILENAME_EXCED_RANGE: msg = "path too long"; break;
    case ERROR_INVALID_NAME: msg = "invalid file name"; break;
    case ERROR_DIRECTORY: msg = "not a directory"; break;
    }
    if (msg) { snprintf(err, cap, "%s: %s", what, msg); return; }
    wchar_t w[256];
    char m[512];
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, w, 256, nullptr);
    if (n) {
        utf8_from_wide_trunc(m, sizeof(m), w);
        u32 len = (u32)strlen(m);
        while (len && (m[len - 1] == '\n' || m[len - 1] == '\r' || m[len - 1] == '.')) m[--len] = 0;
        snprintf(err, cap, "%s: %s", what, m);
    } else {
        snprintf(err, cap, "%s: error %u", what, code);
    }
}

bool fs_stat(const char* path, FsStat* st) {
    *st = {};
    wchar_t w[WCAP];
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!fs_wide(path, w, WCAP) || !GetFileAttributesExW(w, GetFileExInfoStandard, &a)) return false;
    st->exists = true;
    st->is_dir = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    st->is_link = (a.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    st->size = ((u64)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    st->mtime = ((u64)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return true;
}

bool fs_open_read(const char* path, FsFile* f, char* err, u32 cap) {
    f->h = nullptr;
    wchar_t w[WCAP];
    if (!fs_wide(path, w, WCAP)) { snprintf(err, cap, "%s: invalid path", path); return false; }
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) { fs_error(err, cap, path, GetLastError()); return false; }
    f->h = h;
    return true;
}

u32 fs_read_some(FsFile* f, void* buf, u32 n) {
    DWORD got = 0;
    if (!f->h || !ReadFile(f->h, buf, n, &got, nullptr)) return 0;
    return got;
}

void fs_close(FsFile* f) {
    if (f->h) CloseHandle(f->h);
    f->h = nullptr;
}

bool fs_read(const char* path, Vec<char>* out, u64 max, char* err, u32 cap) {
    out->count = 0;
    wchar_t w[WCAP];
    if (!fs_wide(path, w, WCAP)) { snprintf(err, cap, "%s: invalid path", path); return false; }
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) { fs_error(err, cap, path, GetLastError()); return false; }
    LARGE_INTEGER size;
    bool ok = false;
    if (!GetFileSizeEx(h, &size)) {
        fs_error(err, cap, path, GetLastError());
    } else if ((u64)size.QuadPart > max) {
        snprintf(err, cap, "%s: file too large (%llu bytes, limit %llu)", path, (unsigned long long)size.QuadPart, (unsigned long long)max);
    } else if (!vec_reserve(out, (u32)size.QuadPart + 1)) {
        snprintf(err, cap, "%s: out of memory", path);
    } else {
        ok = true;
        u32 total = 0;
        const u32 want = (u32)size.QuadPart;
        while (total < want) {
            DWORD got = 0;
            if (!ReadFile(h, out->data + total, want - total, &got, nullptr)) { fs_error(err, cap, path, GetLastError()); ok = false; break; }
            if (!got) break;    // shrank while reading
            total += got;
        }
        out->count = total;
        out->data[total] = 0;
    }
    CloseHandle(h);
    return ok;
}

bool fs_mkdirs(const char* dir, char* err, u32 cap) {
    FsStat st;
    if (fs_stat(dir, &st)) {
        if (st.is_dir) return true;
        snprintf(err, cap, "%s: exists and is not a directory", dir);
        return false;
    }
    char parent[PATH_CAP];
    str_copy(parent, PATH_CAP, dir);
    char* slash = strrchr(parent, '\\');
    if (slash && slash - parent >= 2 && slash[-1] != ':') {
        *slash = 0;
        if (!fs_mkdirs(parent, err, cap)) return false;
    }
    wchar_t w[WCAP];
    if (!fs_wide(dir, w, WCAP)) { snprintf(err, cap, "%s: invalid path", dir); return false; }
    if (!CreateDirectoryW(w, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        fs_error(err, cap, dir, GetLastError());
        return false;
    }
    return true;
}

static bool write_handle(HANDLE h, const void* data, u32 len) {
    const u8* p = (const u8*)data;
    while (len) {
        DWORD put = 0;
        const DWORD chunk = len > (1u << 24) ? (1u << 24) : len;
        if (!WriteFile(h, p, chunk, &put, nullptr) || !put) return false;
        p += put;
        len -= put;
    }
    return true;
}

bool fs_write_atomic(const char* path, const void* data, u32 len, char* err, u32 cap) {
    char parent[PATH_CAP];
    str_copy(parent, PATH_CAP, path);
    char* slash = strrchr(parent, '\\');
    if (slash && slash > parent) {
        if (slash[-1] == ':') slash[1] = 0;     // "C:\"
        else *slash = 0;
        if (!fs_mkdirs(parent, err, cap)) return false;
    }
    static volatile LONG s_counter;
    char tmp8[PATH_CAP];
    snprintf(tmp8, PATH_CAP, "%s.ade-tmp-%lu-%ld", path, GetCurrentProcessId(), InterlockedIncrement(&s_counter));
    wchar_t w[WCAP], wtmp[WCAP];
    if (!fs_wide(path, w, WCAP) || !fs_wide(tmp8, wtmp, WCAP)) { snprintf(err, cap, "%s: path too long", path); return false; }
    HANDLE h = CreateFileW(wtmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { fs_error(err, cap, path, GetLastError()); return false; }
    const bool wrote = write_handle(h, data, len) && FlushFileBuffers(h);
    const DWORD werr = GetLastError();
    CloseHandle(h);
    if (!wrote) {
        DeleteFileW(wtmp);
        fs_error(err, cap, path, werr);
        return false;
    }
    if (GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES) {
        if (ReplaceFileW(w, wtmp, nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_IGNORE_ACL_ERRORS, nullptr, nullptr))
            return true;
    }
    if (MoveFileExW(wtmp, w, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    const DWORD merr = GetLastError();
    DeleteFileW(wtmp);
    // Last resort (e.g. the target is open without FILE_SHARE_DELETE): overwrite in place.
    h = CreateFileW(w, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { fs_error(err, cap, path, merr); return false; }
    const bool ok = write_handle(h, data, len);
    const DWORD e2 = GetLastError();
    CloseHandle(h);
    if (!ok) fs_error(err, cap, path, e2);
    return ok;
}

bool fs_delete(const char* path, char* err, u32 cap) {
    wchar_t w[WCAP];
    if (!fs_wide(path, w, WCAP)) { snprintf(err, cap, "%s: invalid path", path); return false; }
    if (DeleteFileW(w) || GetLastError() == ERROR_FILE_NOT_FOUND) return true;
    fs_error(err, cap, path, GetLastError());
    return false;
}

// ---- real locations ----

// The final path of an open handle in our form (see fs_real_path).
static bool final_path(HANDLE h, char* out, u32 cap) {
    wchar_t w[WCAP];
    DWORD n = GetFinalPathNameByHandleW(h, w, WCAP, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= WCAP) {      // no drive letter: the volume GUID form, compared like any other path
        n = GetFinalPathNameByHandleW(h, w, WCAP, FILE_NAME_NORMALIZED | VOLUME_NAME_GUID);
        return n && n < WCAP && utf8_from_wide_trunc(out, cap, w) > 0;
    }
    if (!wcsncmp(w, L"\\\\?\\UNC\\", 8)) {
        if (cap < 2) return false;
        out[0] = '\\';
        return utf8_from_wide_trunc(out + 1, cap - 1, w + 7) > 0;
    }
    return utf8_from_wide_trunc(out, cap, !wcsncmp(w, L"\\\\?\\", 4) ? w + 4 : w) > 0;
}

// Length of the part of a normalized path that can't be cut: "C:\" or "\\srv\share".
static u32 path_prefix_len(const char* p) {
    if (p[0] && p[1] == ':') return 3;
    if (p[0] != '\\' || p[1] != '\\') return 0;
    const char* share = strchr(p + 2, '\\');
    const char* end = share ? strchr(share + 1, '\\') : nullptr;
    return end ? (u32)(end - p) : (u32)strlen(p);
}

bool fs_real_path(const char* path, char* out, u32 cap) {
    const u32 len = (u32)strlen(path);
    char cur[PATH_CAP];
    if (!len || len >= PATH_CAP || !cap) return false;
    memcpy(cur, path, len + 1);
    const u32 prefix = path_prefix_len(path);
    u32 cut = len;              // path[cut..] is the part that doesn't exist (starts with '\')
    for (;;) {
        wchar_t w[WCAP];
        if (!fs_wide(cur, w, WCAP)) return false;
        const DWORD attr = GetFileAttributesW(w);       // the entry itself, links not followed
        if (attr != INVALID_FILE_ATTRIBUTES) {
            HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                const bool ok = final_path(h, out, cap);
                CloseHandle(h);
                if (!ok) return false;
                u32 n = (u32)strlen(out);
                if (cut < len) {
                    if (n && out[n - 1] == '\\') --n;
                    if (n + (len - cut) + 1 > cap) return false;
                    memcpy(out + n, path + cut, len - cut + 1);
                }
                return true;
            }
            if (attr & FILE_ATTRIBUTE_REPARSE_POINT) return false;     // a link that can't be followed
        }
        // Missing (or not openable, and not a link): look at the parent.
        u32 k = cut;
        while (k > 0 && path[k - 1] != '\\') --k;
        if (!k) break;
        const u32 sep = k - 1;
        if (sep < (prefix == 3 ? 2u : prefix)) break;
        cut = sep;
        if (cut == 2 && prefix == 3) {      // the drive root itself: "C:\"
            cur[0] = path[0];
            cur[1] = ':';
            cur[2] = '\\';
            cur[3] = 0;
        } else {
            memcpy(cur, path, cut);
            cur[cut] = 0;
        }
    }
    // Nothing of it exists (no drive / share): nothing can be a link.
    return str_copy(out, cap, path) == len;
}

bool fs_confine(const char* root, const char* path, char* out, u32 cap) {
    char rr[PATH_CAP], rp[PATH_CAP];
    if (!fs_real_path(root, rr, PATH_CAP) || !fs_real_path(path, rp, PATH_CAP) || !path_inside(rp, rr)) return false;
    u32 rn = (u32)strlen(rr);
    if (rn && rr[rn - 1] == '\\') --rn;
    const char* rel = rp + rn;
    while (*rel == '\\') ++rel;
    const u32 n = str_copy(out, cap, root);
    if (!*rel) return n == strlen(root);
    const bool sep = n && out[n - 1] != '\\';
    if (n + (sep ? 1 : 0) + strlen(rel) + 1 > cap) return false;
    if (sep) str_append(out, cap, "\\");
    str_append(out, cap, rel);
    return true;
}

// ---- text ----

bool text_is_binary(const char* data, u32 len) {
    if (len >= 2 && (((u8)data[0] == 0xFF && (u8)data[1] == 0xFE) || ((u8)data[0] == 0xFE && (u8)data[1] == 0xFF))) return false;
    const u32 n = len < 8192 ? len : 8192;
    u32 ctrl = 0;
    for (u32 i = 0; i < n; ++i) {
        const u8 c = (u8)data[i];
        if (!c) return true;
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f' && c != 0x1B) ++ctrl;
    }
    return n >= 32 && ctrl * 10 > n;
}

static bool detect_crlf(const char* s, u32 len) {
    u32 lf = 0, crlf = 0;
    for (u32 i = 0; i < len; ++i)
        if (s[i] == '\n') {
            ++lf;
            if (i && s[i - 1] == '\r') ++crlf;
        }
    return crlf && crlf == lf;
}

bool text_decode(const char* data, u32 len, Vec<char>* out, TextFormat* fmt) {
    out->count = 0;
    *fmt = {};
    const u8* b = (const u8*)data;
    if (len >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) {
        const bool be = b[0] == 0xFE;
        fmt->enc = be ? ENC_UTF16BE : ENC_UTF16LE;
        const u32 units = (len - 2) / 2;
        wchar_t* w = (wchar_t*)malloc(((size_t)units + 1) * sizeof(wchar_t));
        if (!w) return false;
        for (u32 i = 0; i < units; ++i) {
            const u8 lo = b[2 + i * 2 + (be ? 1 : 0)], hi = b[2 + i * 2 + (be ? 0 : 1)];
            w[i] = (wchar_t)(lo | (hi << 8));
        }
        const int need = units ? WideCharToMultiByte(CP_UTF8, 0, w, (int)units, nullptr, 0, nullptr, nullptr) : 0;
        bool ok = need >= 0 && vec_reserve(out, (u32)need + 1);
        if (ok && need) WideCharToMultiByte(CP_UTF8, 0, w, (int)units, out->data, need, nullptr, nullptr);
        free(w);
        if (!ok) return false;
        out->count = (u32)need;
        out->data[out->count] = 0;
    } else {
        u32 skip = 0;
        if (len >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) { fmt->enc = ENC_UTF8_BOM; skip = 3; }
        buf_append(out, data + skip, len - skip);
        if (!out->data && !vec_reserve(out, 1)) return false;
        if (out->count == 0) out->data[0] = 0;
    }
    fmt->crlf = detect_crlf(out->data, out->count);
    return true;
}

void text_to_lf(Vec<char>* s) {
    u32 j = 0;
    for (u32 i = 0; i < s->count; ++i) {
        if (s->data[i] == '\r' && i + 1 < s->count && s->data[i + 1] == '\n') continue;
        s->data[j++] = s->data[i];
    }
    s->count = j;
    if (s->data) s->data[j] = 0;
}

void text_encode(const char* utf8, u32 len, const TextFormat* fmt, Vec<char>* out) {
    out->count = 0;
    Vec<char> norm = {};
    if (fmt->crlf) {
        vec_reserve(&norm, len + len / 16 + 2);
        for (u32 i = 0; i < len; ++i) {
            if (utf8[i] == '\r' && i + 1 < len && utf8[i + 1] == '\n') continue;
            if (utf8[i] == '\n') buf_append(&norm, "\r\n", 2);
            else buf_append(&norm, utf8 + i, 1);
        }
        utf8 = norm.data ? norm.data : "";
        len = norm.count;
    }
    if (fmt->enc == ENC_UTF16LE || fmt->enc == ENC_UTF16BE) {
        const bool be = fmt->enc == ENC_UTF16BE;
        const int units = len ? MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, nullptr, 0) : 0;
        wchar_t* w = (wchar_t*)malloc(((size_t)units + 1) * sizeof(wchar_t));
        if (w && vec_reserve(out, (u32)units * 2 + 3)) {
            if (units) MultiByteToWideChar(CP_UTF8, 0, utf8, (int)len, w, units);
            const char bom[2] = { (char)(be ? 0xFE : 0xFF), (char)(be ? 0xFF : 0xFE) };
            buf_append(out, bom, 2);
            for (int i = 0; i < units; ++i) {
                const char pair[2] = { (char)(be ? w[i] >> 8 : w[i] & 0xFF), (char)(be ? w[i] & 0xFF : w[i] >> 8) };
                buf_append(out, pair, 2);
            }
        }
        free(w);
    } else {
        if (fmt->enc == ENC_UTF8_BOM) buf_append(out, "\xEF\xBB\xBF", 3);
        buf_append(out, utf8, len);
    }
    if (!out->data) vec_reserve(out, 1);
    vec_free(&norm);
}

// ---- walk ----

namespace {
struct Walker {
    wchar_t wpath[WCAP];        // current directory, "\\?\..." form
    u32 wlen;
    char rel[PATH_CAP];
    u32 rlen;
    WalkFn fn;
    void* user;
    u32 max_depth;
    bool stop;
};
}  // namespace

static void walk_dir(Walker* w, u32 depth) {
    if (w->wlen + 3 >= WCAP) return;
    wcscpy_s(w->wpath + w->wlen, WCAP - w->wlen, L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(w->wpath, FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    w->wpath[w->wlen] = 0;
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[1024];
        if (!utf8_from_wide_trunc(name, sizeof(name), fd.cFileName)) continue;
        const u32 nlen = (u32)strlen(name), wn = (u32)wcslen(fd.cFileName);
        if (w->rlen + nlen + 2 >= PATH_CAP || w->wlen + wn + 2 >= WCAP) continue;
        const u32 rsave = w->rlen, wsave = w->wlen;
        if (w->rlen) w->rel[w->rlen++] = '/';
        memcpy(w->rel + w->rlen, name, nlen + 1);
        w->rlen += nlen;
        WalkEntry e = {};
        e.rel = w->rel;
        e.name = w->rel + w->rlen - nlen;
        e.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.is_link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        e.size = ((u64)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        e.mtime = ((u64)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
        e.depth = depth;
        const WalkAction a = w->fn(w->user, &e);
        if (a == WALK_STOP) w->stop = true;
        else if (a == WALK_CONTINUE && e.is_dir && !e.is_link && depth + 1 < w->max_depth) {
            w->wpath[w->wlen++] = L'\\';
            memcpy(w->wpath + w->wlen, fd.cFileName, (wn + 1) * sizeof(wchar_t));
            w->wlen += wn;
            walk_dir(w, depth + 1);
            w->wlen = wsave;
            w->wpath[wsave] = 0;
        }
        w->rlen = rsave;
        w->rel[rsave] = 0;
    } while (!w->stop && FindNextFileW(h, &fd));
    FindClose(h);
}

bool fs_walk(const char* dir, u32 max_depth, WalkFn fn, void* user) {
    Walker* w = (Walker*)malloc(sizeof(Walker));
    if (!w) return false;
    bool ok = fs_wide(dir, w->wpath, WCAP);
    if (ok) {
        w->wlen = (u32)wcslen(w->wpath);
        while (w->wlen > 7 && w->wpath[w->wlen - 1] == L'\\') w->wpath[--w->wlen] = 0;
        const DWORD a = GetFileAttributesW(w->wpath);
        ok = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    }
    if (ok) {
        w->rel[0] = 0;
        w->rlen = 0;
        w->fn = fn;
        w->user = user;
        w->max_depth = max_depth ? max_depth : 1;
        w->stop = false;
        walk_dir(w, 0);
    }
    free(w);
    return ok;
}

void base64_encode(const void* data, u32 len, Vec<char>* out) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    out->count = 0;
    const u64 need = ((u64)len + 2) / 3 * 4 + 1;
    if (need > 0xFFFFFFF0u || !vec_reserve(out, (u32)need)) return;
    const u8* p = (const u8*)data;
    char* o = out->data;
    u32 i = 0;
    for (; i + 2 < len; i += 3) {
        const u32 v = (u32)p[i] << 16 | (u32)p[i + 1] << 8 | p[i + 2];
        *o++ = tbl[v >> 18];
        *o++ = tbl[(v >> 12) & 63];
        *o++ = tbl[(v >> 6) & 63];
        *o++ = tbl[v & 63];
    }
    if (i < len) {
        const u32 v = (u32)p[i] << 16 | (i + 1 < len ? (u32)p[i + 1] << 8 : 0);
        *o++ = tbl[v >> 18];
        *o++ = tbl[(v >> 12) & 63];
        *o++ = i + 1 < len ? tbl[(v >> 6) & 63] : '=';
        *o++ = '=';
    }
    *o = 0;
    out->count = (u32)(o - out->data);
}

bool base64_decode(const char* s, u32 len, Vec<char>* out) {
    out->count = 0;
    if (!vec_reserve(out, len / 4 * 3 + 4)) return false;
    u32 acc = 0, bits = 0, pad = 0;
    u8* o = (u8*)out->data;
    for (u32 i = 0; i < len; ++i) {
        const char c = s[i];
        u32 v;
        if (c >= 'A' && c <= 'Z') v = (u32)(c - 'A');
        else if (c >= 'a' && c <= 'z') v = (u32)(c - 'a') + 26;
        else if (c >= '0' && c <= '9') v = (u32)(c - '0') + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else if (c == '=') { ++pad; continue; }
        else if (c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
        else return false;
        if (pad) return false;          // data after padding
        acc = acc << 6 | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            *o++ = (u8)(acc >> bits);
        }
    }
    if (pad > 2 || bits >= 6) return false;     // a lone trailing character
    out->count = (u32)(o - (u8*)out->data);
    return true;
}

const char* media_sniff(const void* data, u32 n) {
    const u8* b = (const u8*)data;
    if (n >= 8 && !memcmp(b, "\x89PNG\r\n\x1a\n", 8)) return "image/png";
    if (n >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return "image/jpeg";
    if (n >= 6 && (!memcmp(b, "GIF87a", 6) || !memcmp(b, "GIF89a", 6))) return "image/gif";
    if (n >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WEBP", 4)) return "image/webp";
    if (n >= 5 && !memcmp(b, "%PDF-", 5)) return "application/pdf";
    return nullptr;
}
