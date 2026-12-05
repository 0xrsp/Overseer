// Instruction file reading for prompt assembly: UTF-8 / UTF-16 decoded, LF line ends, cut at 256 KB. Also the
// project's own instructions file (prompt_project_instructions).
#include "agent/fsutil.h"
#include "agent/glob.h"
#include "project/prompt.h"
#include "zc/json.h"
#include "zc/pathsafe.h"
#include "zc/str.h"
#include <stdlib.h>
#include <string.h>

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

void prompt_project_instructions(const char* saved, const char* main_root, const char* file, Vec<char>* out) {
    out->count = 0;
    if (saved) buf_append(out, saved, (u32)strlen(saved));
    while (out->count && (out->data[out->count - 1] == '\n' || out->data[out->count - 1] == ' ')) --out->count;
    if (file && file[0]) {
        char path[PATH_CAP] = "", dir[PATH_CAP];
        Vec<char> text = {};
        bool cut = false, ok = false;
        u64 size = 0;
        // Never a network or device path: even opening \\host\share sends the user's NTLM credentials there.
        const bool base = main_root && main_root[0];
        if (!path_is_network_form(file) && (base || path_is_absolute(file)) &&
            path_resolve(base ? main_root : "C:\\", file, path, sizeof(path)) && !path_is_network_form(path) && path_abs_safe(path)) {
            // Confined to its own folder: the file the user named, not where a link at that name would lead.
            str_copy(dir, sizeof(dir), path);
            u32 slash = 0;
            for (u32 i = 0; dir[i]; ++i)
                if (dir[i] == '\\') slash = i;
            dir[slash == 2 ? 3 : slash] = 0;        // "C:\x.md" -> "C:\"
            ok = slash && prompt_read_instruction_file(dir, path, &text, &cut, &size);
        }
        if (out->count) buf_append(out, "\n\n", 2);
        if (ok) {
            buf_printf(out, "From %s:\n\n", path);
            buf_append(out, text.data, text.count);
            if (cut)
                buf_printf(out, "\n\n[The file is cut here: it has %llu KB, only the first 256 KB are included. Read the rest "
                                "with the read tool when it matters.]", (unsigned long long)((size + 1023) / 1024));
        } else {
            buf_printf(out, "[The project's instructions file %s couldn't be read (missing, empty, not text, or a link out "
                            "of its folder).]", path[0] ? path : file);
        }
        vec_free(&text);
    }
    vec_push(out, '\0');
    --out->count;
}
