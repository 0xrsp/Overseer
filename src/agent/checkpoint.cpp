// Checkpoints: content-addressed blobs + append-only index (see checkpoint.h).
#include "agent/checkpoint.h"
#include "agent/fsutil.h"
#include "core/json.h"
#include "core/str.h"
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
constexpr u64 CP_FILE_MAX = 64 * MiB;
constexpr u64 CP_INDEX_MAX = 256 * MiB;
}  // namespace

static bool sha256(const void* data, u32 len, u8 out[32]) {
    return BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)data, len, out, 32));
}

static void hex32(const u8 h[32], char out[65]) {
    static const char d[] = "0123456789abcdef";
    for (u32 i = 0; i < 32; ++i) {
        out[i * 2] = d[h[i] >> 4];
        out[i * 2 + 1] = d[h[i] & 15];
    }
    out[64] = 0;
}

static bool unhex32(const char* s, u8 out[32]) {
    for (u32 i = 0; i < 64; ++i) {
        const char c = s[i];
        const u32 v = c >= '0' && c <= '9' ? (u32)(c - '0') : c >= 'a' && c <= 'f' ? (u32)(c - 'a' + 10) : 99;
        if (v > 15) return false;
        if (i & 1) out[i / 2] |= (u8)v;
        else out[i / 2] = (u8)(v << 4);
    }
    return true;
}

static void blob_path(const Checkpoints* cp, const u8 hash[32], char* out, u32 cap) {
    char hex[65];
    hex32(hash, hex);
    snprintf(out, cap, "%s\\blobs\\%s", cp->dir, hex);
}

static const char* entry_path(const Checkpoints* cp, const CpEntry* e) { return cp->strs.data + e->path; }

static bool add_entry(Checkpoints* cp, u32 turn, const char* path, const u8* hash, bool existed) {
    CpEntry* e = vec_push(&cp->entries);
    if (!e) return false;
    e->turn = turn;
    e->path = cp->strs.count;
    e->existed = existed;
    if (hash) memcpy(e->hash, hash, 32);
    buf_append(&cp->strs, path, (u32)strlen(path) + 1);
    return true;
}

static void void_from(Checkpoints* cp, u32 turn) {
    u32 j = 0;
    for (u32 i = 0; i < cp->entries.count; ++i)
        if (cp->entries.data[i].turn < turn) cp->entries.data[j++] = cp->entries.data[i];
    cp->entries.count = j;
}

static bool index_append(Checkpoints* cp, const char* line) {
    DWORD put = 0;
    const DWORD len = (DWORD)strlen(line);
    return cp->index && WriteFile(cp->index, line, len, &put, nullptr) && put == len && FlushFileBuffers(cp->index);
}

static void parse_index(Checkpoints* cp, char* text, u32 len) {
    char* s = text;
    char* end = text + len;
    while (s < end) {
        char* nl = (char*)memchr(s, '\n', end - s);
        if (!nl) break;     // torn last line
        *nl = 0;
        u32 turn = 0;
        int used = 0;
        if (s[0] == 'r' && sscanf(s, "r %u", &turn) == 1) {
            void_from(cp, turn);
        } else if (s[0] == 'w' && sscanf(s, "w %u %n", &turn, &used) == 1 && used > 0) {
            const char* h = s + used;
            u8 hash[32] = {};
            bool existed = true;
            if (h[0] == '-' && h[1] == ' ') { existed = false; h += 2; }
            else if (strlen(h) > 65 && unhex32(h, hash) && h[64] == ' ') h += 65;
            else h = nullptr;
            if (h && *h) add_entry(cp, turn, h, existed ? hash : nullptr, existed);
        }
        s = nl + 1;
    }
}

bool cp_open(Checkpoints* cp, const char* dir, char* err, u32 cap) {
    *cp = {};
    str_copy(cp->dir, PATH_CAP, dir);
    char blobs[PATH_CAP], index[PATH_CAP];
    snprintf(blobs, PATH_CAP, "%s\\blobs", dir);
    snprintf(index, PATH_CAP, "%s\\index.log", dir);
    if (!fs_mkdirs(blobs, err, cap)) return false;
    Vec<char> text = {};
    FsStat st;
    if (fs_stat(index, &st) && !st.is_dir) {
        if (!fs_read(index, &text, CP_INDEX_MAX, err, cap)) { vec_free(&text); return false; }
        parse_index(cp, text.data, text.count);
    }
    wchar_t w[PATH_CAP + 16];
    if (!fs_wide(index, w, ARRAY_COUNT(w))) { str_copy(err, cap, "checkpoint path too long"); vec_free(&text); return false; }
    HANDLE h = CreateFileW(w, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        fs_error(err, cap, index, GetLastError());
        vec_free(&text);
        cp_close(cp);
        return false;
    }
    cp->index = h;
    if (text.count && text.data[text.count - 1] != '\n') index_append(cp, "\n");   // seal a torn line
    vec_free(&text);
    return true;
}

void cp_close(Checkpoints* cp) {
    if (cp->index) CloseHandle(cp->index);
    vec_free(&cp->entries);
    vec_free(&cp->strs);
    *cp = {};
}

void cp_begin_turn(Checkpoints* cp, u32 turn) { cp->turn = turn; }

bool cp_before_write(Checkpoints* cp, const char* path, char* err, u32 cap) {
    for (u32 i = cp->entries.count; i-- > 0;) {
        const CpEntry* e = &cp->entries.data[i];
        if (e->turn != cp->turn) break;     // entries are in time order: older turns come first
        if (path_ieq(entry_path(cp, e), path)) return true;
    }
    FsStat st;
    char line[PATH_CAP + 128];
    if (!fs_stat(path, &st)) {
        snprintf(line, sizeof(line), "w %u - %s\n", cp->turn, path);
        if (!index_append(cp, line)) { snprintf(err, cap, "can't write the checkpoint index"); return false; }
        return add_entry(cp, cp->turn, path, nullptr, false);
    }
    if (st.is_dir) { snprintf(err, cap, "%s is a directory", path); return false; }
    Vec<char> data = {};
    if (!fs_read(path, &data, CP_FILE_MAX, err, cap)) { vec_free(&data); return false; }
    u8 hash[32];
    bool ok = sha256(data.data ? data.data : "", data.count, hash);
    if (!ok) snprintf(err, cap, "SHA-256 failed");
    char blob[PATH_CAP];
    blob_path(cp, hash, blob, PATH_CAP);
    FsStat bst;
    if (ok && !(fs_stat(blob, &bst) && bst.size == data.count)) ok = fs_write_atomic(blob, data.data ? data.data : "", data.count, err, cap);
    vec_free(&data);
    if (!ok) return false;
    char hex[65];
    hex32(hash, hex);
    snprintf(line, sizeof(line), "w %u %s %s\n", cp->turn, hex, path);
    if (!index_append(cp, line)) { snprintf(err, cap, "can't write the checkpoint index"); return false; }
    return add_entry(cp, cp->turn, path, hash, true);
}

// Earliest entry for `path` with turn >= from_turn.
static const CpEntry* first_entry(const Checkpoints* cp, const char* path, u32 from_turn) {
    for (u32 i = 0; i < cp->entries.count; ++i) {
        const CpEntry* e = &cp->entries.data[i];
        if (e->turn >= from_turn && path_ieq(entry_path(cp, e), path)) return e;
    }
    return nullptr;
}

u32 cp_changed_files(const Checkpoints* cp, u32 from_turn, Vec<char>* out) {
    u32 n = 0;
    for (u32 i = 0; i < cp->entries.count; ++i) {
        const CpEntry* e = &cp->entries.data[i];
        if (e->turn >= from_turn && first_entry(cp, entry_path(cp, e), from_turn) == e) {
            buf_append(out, entry_path(cp, e), (u32)strlen(entry_path(cp, e)) + 1);
            ++n;
        }
    }
    return n;
}

static bool read_blob(const Checkpoints* cp, const CpEntry* e, Vec<char>* out) {
    char blob[PATH_CAP], err[256];
    blob_path(cp, e->hash, blob, PATH_CAP);
    return fs_read(blob, out, CP_FILE_MAX, err, sizeof(err));
}

bool cp_original(const Checkpoints* cp, const char* path, u32 from_turn, Vec<char>* out, bool* existed) {
    out->count = 0;
    const CpEntry* e = first_entry(cp, path, from_turn);
    if (!e) return false;
    *existed = e->existed;
    if (!e->existed) {
        buf_append(out, "", 0);
        return true;
    }
    return read_blob(cp, e, out);
}

bool cp_rewind(Checkpoints* cp, u32 to_turn, Vec<char>* report) {
    bool all_ok = true;
    Vec<char> data = {};
    for (u32 i = 0; i < cp->entries.count; ++i) {
        const CpEntry* e = &cp->entries.data[i];
        if (e->turn < to_turn || first_entry(cp, entry_path(cp, e), to_turn) != e) continue;
        const char* path = entry_path(cp, e);
        char err[512] = "";
        bool ok;
        if (!e->existed) {
            ok = fs_delete(path, err, sizeof(err));
            if (ok && report) buf_printf(report, "deleted %s\n", path);
        } else {
            ok = read_blob(cp, e, &data);
            if (!ok) snprintf(err, sizeof(err), "checkpoint data missing for %s", path);
            else ok = fs_write_atomic(path, data.data ? data.data : "", data.count, err, sizeof(err));
            if (ok && report) buf_printf(report, "restored %s\n", path);
        }
        if (!ok) {
            all_ok = false;
            if (report) buf_printf(report, "FAILED %s: %s\n", path, err);
        }
    }
    vec_free(&data);
    if (!all_ok) return false;
    char line[64];
    snprintf(line, sizeof(line), "r %u\n", to_turn);
    index_append(cp, line);
    void_from(cp, to_turn);
    return true;
}
