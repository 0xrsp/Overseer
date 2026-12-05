// Instruction file reading for prompt assembly: UTF-8 / UTF-16 decoded, LF line ends, cut at 256 KB.
#include "agent/fsutil.h"
#include "core/json.h"
#include <stdlib.h>

namespace {
constexpr u32 INSTR_FILE_MAX = 256 * 1024;
}  // namespace

// Declared in prompt.cpp. False when the file is missing, a folder, unreadable or empty after trimming, or a link
// leading outside `root` (a cloned repo's AGENTS.md -> ~/.ssh/id_rsa would go to the provider in the prompt; a
// CLAUDE.md -> AGENTS.md link inside the repo is fine).
bool prompt_read_instruction_file(const char* root, const char* path, Vec<char>* out, bool* cut, u64* size) {
    out->count = 0;
    *cut = false;
    *size = 0;
    char real[PATH_CAP];
    if (!fs_confine(root, path, real, sizeof(real))) return false;
    FsStat st;
    if (!fs_stat(path, &st) || st.is_dir) return false;
    *size = st.size;
    FsFile f;
    char err[256];
    if (!fs_open_read(path, &f, err, sizeof(err))) return false;
    const u32 want = st.size < INSTR_FILE_MAX ? (u32)st.size : INSTR_FILE_MAX;
    char* raw = (char*)malloc((size_t)want + 1);
    u32 got = 0;
    if (raw) {
        while (got < want) {
            const u32 n = fs_read_some(&f, raw + got, want - got);
            if (!n) break;
            got += n;
        }
    }
    fs_close(&f);
    if (!raw) return false;
    *cut = st.size > got;
    if (*cut) {     // whole lines only (and never half a UTF-8 sequence)
        u32 k = got;
        while (k && raw[k - 1] != '\n') --k;
        if (k) got = k;
    }
    TextFormat fmt;
    Vec<char> text = {};
    const bool ok = text_decode(raw, got, &text, &fmt);
    free(raw);
    if (!ok) {
        vec_free(&text);
        return false;
    }
    text_to_lf(&text);
    u32 s = 0, e = text.count;
    while (s < e && (text.data[s] == '\n' || text.data[s] == ' ' || text.data[s] == '\t')) ++s;
    while (e > s && (text.data[e - 1] == '\n' || text.data[e - 1] == ' ' || text.data[e - 1] == '\t' || text.data[e - 1] == 0)) --e;
    buf_append(out, text.data + s, e - s);
    vec_free(&text);
    return out->count > 0;
}
