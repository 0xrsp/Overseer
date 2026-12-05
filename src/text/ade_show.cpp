// Pure helpers of the ade UI tools (see ade_show.h).
#include "text/ade_show.h"
#include "text/diff.h"
#include "zc/pathsafe.h"
#include "zc/text.h"
#include <stdio.h>
#include <string.h>

// ---- one line -----------------------------------------------------------------------------------------------

static u32 utf8_floor(const char* s, u32 n) {      // n moved back to a character boundary
    while (n && ((u8)s[n] & 0xC0) == 0x80) --n;
    return n;
}

u32 show_one_line(const char* s, u32 max_bytes, char* out, u32 cap) {
    if (!cap) return 0;
    out[0] = 0;
    if (!s) return 0;
    // Line breaks / tabs to spaces first (text_clean would drop them and join the words around them).
    char flat[2048];
    u32 n = 0;
    for (const char* p = s; *p && n + 1 < sizeof(flat); ++p) flat[n++] = (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p;
    flat[n] = 0;        // a sequence cut here is invalid UTF-8: text_clean drops it
    char clean[2048];
    text_clean(clean, sizeof(clean), flat);
    // Collapse spaces, trim.
    u32 len = 0;
    bool space = true;      // at the start: leading spaces dropped
    for (const char* p = clean; *p; ++p) {
        if (*p == ' ' && space) continue;
        space = *p == ' ';
        clean[len++] = *p;
    }
    while (len && clean[len - 1] == ' ') --len;
    clean[len] = 0;
    u32 lim = max_bytes < cap - 1 ? max_bytes : cap - 1;
    if (len <= lim) {
        memcpy(out, clean, len + 1);
        return len;
    }
    lim = lim > 3 ? utf8_floor(clean, lim - 3) : 0;
    while (lim && clean[lim - 1] == ' ') --lim;
    memcpy(out, clean, lim);
    u32 o = lim;
    for (u32 i = 0; i < 3 && o + 1 < cap; ++i) out[o++] = '.';
    out[o] = 0;
    return o;
}

// ---- file kinds ---------------------------------------------------------------------------------------------

static bool ext_in(const char* ext, const char* const* list, u32 n) {
    for (u32 i = 0; i < n; ++i) {
        const char* a = ext;
        const char* b = list[i];
        while (*a && *b && (*a >= 'A' && *a <= 'Z' ? *a - 'A' + 'a' : *a) == *b) ++a, ++b;
        if (!*a && !*b) return true;
    }
    return false;
}

u8 show_file_kind(const char* path) {
    if (!path || !path[0] || path_opens_as_program(path)) return SHOW_REFUSE;
    const char* ext = nullptr;
    for (const char* p = path; *p; ++p) {
        if (*p == '.') ext = p + 1;
        else if (*p == '\\' || *p == '/' || *p == ':') ext = nullptr;
    }
    if (!ext || !*ext) return SHOW_REFUSE;
    static const char* const IMAGE[] = { "png", "jpg", "jpeg", "gif", "webp" };
    if (ext_in(ext, IMAGE, ARRAY_COUNT(IMAGE))) return SHOW_IMAGE;
    if (path_plain_document(path)) return SHOW_DOCUMENT;
    // Source text that opens in an editor. Not here: anything an interpreter runs (py, js, ps1, sh, ...;
    // path_opens_as_program refuses those anyway), types a browser renders as a page (html, svg, xml, mht), project
    // files an IDE builds on load (sln, *proj, props, targets, gradle) and spreadsheets (csv: formulas, DDE).
    static const char* const TEXT[] = {
        "c", "h", "cc", "cpp", "cxx", "hh", "hpp", "hxx", "inl", "ipp", "m", "mm", "rs", "go", "java", "kt", "kts",
        "cs", "fs", "swift", "scala", "dart", "zig", "nim", "ts", "tsx", "mts", "cts", "jsx", "vue", "svelte", "css",
        "scss", "sass", "less", "diff", "patch", "sql", "cmake", "proto", "glsl", "hlsl", "frag", "vert", "asm", "s",
        "ld", "def", "properties", "env", "editorconfig", "gitignore", "gitattributes", "lock", "rst", "adoc",
    };
    return ext_in(ext, TEXT, ARRAY_COUNT(TEXT)) ? SHOW_DOCUMENT : SHOW_REFUSE;
}

// ---- diff text ----------------------------------------------------------------------------------------------

namespace {
struct Budget {
    Vec<char>* out;
    u32 left;
    bool full;
    bool oom;
};
}  // namespace

// Appends one line (text + '\n'); false once the budget is used up (the line cut with "...").
static bool put_line(Budget* b, const char* prefix, u32 plen, const char* s, u32 len) {
    if (b->full) return false;
    const u32 need = plen + len + 1;
    if (need <= b->left) {
        b->oom |= !vec_append(b->out, prefix, plen) || !vec_append(b->out, s, len) || !vec_push(b->out, '\n');
        b->left -= need;
        return true;
    }
    if (b->left > plen + 4) {       // what fits of it, then "..."
        const u32 n = utf8_floor(s, b->left - plen - 4);
        b->oom |= !vec_append(b->out, prefix, plen) || !vec_append(b->out, s, n) || !vec_append(b->out, "...\n", 4);
    }
    b->left = 0;
    b->full = true;
    return false;
}

bool show_diff_text(const char* name, const char* a, u32 a_len, bool a_exists, const char* b, u32 b_len, bool b_exists,
                    u32 budget, Vec<char>* out, bool* cut) {
    *cut = false;
    if (!a) {
        a = "";
        a_len = 0;
    }
    if (!b) {
        b = "";
        b_len = 0;
    }
    DiffResult r = {};
    if (!diff_lines(&r, a, a_len, b, b_len, 3)) {
        diff_free(&r);
        return false;
    }
    Budget bg = { out, budget, false, false };
    const char* an = a_exists ? name : "/dev/null";
    const char* bn = b_exists ? name : "/dev/null";
    put_line(&bg, "--- ", 4, an, (u32)strlen(an));
    put_line(&bg, "+++ ", 4, bn, (u32)strlen(bn));
    u32 more = 0;           // diff lines left out
    for (u32 h = 0; h < r.hunks.count; ++h) {
        const DiffHunk* hk = &r.hunks.data[h];
        if (bg.full) {
            more += 1 + hk->op_count;
            continue;
        }
        char line[96];
        const int n = snprintf(line, sizeof(line), "@@ -%u,%u +%u,%u @@", hk->a_count ? hk->a_start + 1 : hk->a_start, hk->a_count,
                               hk->b_count ? hk->b_start + 1 : hk->b_start, hk->b_count);
        if (!put_line(&bg, "", 0, line, n > 0 ? (u32)n : 0)) {
            more += 1 + hk->op_count;
            continue;
        }
        for (u32 k = hk->first_op; k < hk->first_op + hk->op_count; ++k) {
            if (bg.full) {
                more += hk->first_op + hk->op_count - k;
                break;
            }
            const DiffOp* op = &r.ops.data[k];
            const bool ins = op->kind == DIFF_INSERT;
            const DiffLine* l = ins ? &r.b.data[op->b_line] : &r.a.data[op->a_line];
            const char* mark = op->kind == DIFF_EQUAL ? " " : op->kind == DIFF_DELETE ? "-" : "+";
            if (!put_line(&bg, mark, 1, (ins ? b : a) + l->off, l->len)) more += hk->first_op + hk->op_count - k - 1;
        }
    }
    if (bg.full) {
        *cut = true;
        char note[64];
        const int n = snprintf(note, sizeof(note), "... (diff cut: %u more lines)\n", more);
        if (n > 0) bg.oom |= !vec_append(out, note, (u32)n);
    }
    diff_free(&r);
    return !bg.oom;
}
