// write, edit, multi_edit: whole-file writes and exact string replacement. Every change is checkpointed first;
// encoding (BOM, UTF-16) and CRLF line endings of existing files are kept.
#include "agent/checkpoint.h"
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr u64 EDIT_MAX = 16 * MiB;
constexpr u32 MULTI_EDIT_MAX = 100;

struct EditOp {
    const char* old_s;
    u32 old_len;
    const char* new_s;
    u32 new_len;
    bool all;
};
}  // namespace

static u32 count_lines(const char* s, u32 len) {
    if (!len) return 0;
    u32 n = 1;
    for (u32 i = 0; i + 1 < len; ++i)
        if (s[i] == '\n') ++n;
    return n;
}

static const char* find_bytes(const char* hay, u32 hlen, const char* needle, u32 nlen) {
    if (!nlen || nlen > hlen) return nullptr;
    const char* end = hay + hlen - nlen + 1;
    for (const char* p = hay; p < end;) {
        p = (const char*)memchr(p, needle[0], end - p);
        if (!p) return nullptr;
        if (!memcmp(p, needle, nlen)) return p;
        ++p;
    }
    return nullptr;
}

static u32 count_matches(const char* hay, u32 hlen, const char* needle, u32 nlen) {
    u32 n = 0;
    for (const char* p = hay; (p = find_bytes(p, hlen - (u32)(p - hay), needle, nlen)) != nullptr; p += nlen) ++n;
    return n;
}

static void to_crlf(const char* s, u32 len, Vec<char>* out) {
    out->count = 0;
    for (u32 i = 0; i < len; ++i) {
        if (s[i] == '\n' && !(i && s[i - 1] == '\r')) buf_append(out, "\r", 1);
        buf_append(out, s + i, 1);
    }
    if (!out->data) buf_append(out, "", 0);
}

static void to_lf(const char* s, u32 len, Vec<char>* out) {
    out->count = 0;
    buf_append(out, s, len);
    if (!out->data) buf_append(out, "", 0);
    text_to_lf(out);
}

// Applies one edit to `text` (LF-normalized when the file is CRLF). False with a message in err.
static bool apply_edit(Vec<char>* text, bool crlf_file, const EditOp* op, const char* shown, u32* replaced, u32* first_line,
                       char* err, u32 cap) {
    if (!op->old_len) { snprintf(err, cap, "old_string is empty. Use write to create or overwrite a whole file"); return false; }
    Vec<char> old_v = {}, new_v = {};
    // CRLF files are edited in LF form; the model may still send CRLF.
    if (crlf_file) {
        to_lf(op->old_s, op->old_len, &old_v);
        to_lf(op->new_s, op->new_len, &new_v);
    } else {
        buf_append(&old_v, op->old_s, op->old_len);
        buf_append(&new_v, op->new_s, op->new_len);
    }
    bool ok = false;
    do {
        if (old_v.count == new_v.count && !memcmp(old_v.data, new_v.data, old_v.count)) {
            snprintf(err, cap, "old_string and new_string are identical; nothing to change");
            break;
        }
        u32 n = count_matches(text->data, text->count, old_v.data, old_v.count);
        if (!n && !crlf_file && memchr(old_v.data, '\n', old_v.count)) {
            // Mixed line endings: try the CRLF form of the strings.
            Vec<char> o2 = {}, n2 = {};
            to_crlf(old_v.data, old_v.count, &o2);
            to_crlf(new_v.data, new_v.count, &n2);
            n = count_matches(text->data, text->count, o2.data, o2.count);
            if (n) {
                vec_free(&old_v);
                vec_free(&new_v);
                old_v = o2;
                new_v = n2;
            } else {
                vec_free(&o2);
                vec_free(&n2);
            }
        }
        if (!n) {
            snprintf(err, cap, "old_string was not found in %s. It must match the file exactly, including whitespace and "
                               "indentation; read the file again and copy the exact text", shown);
            break;
        }
        if (n > 1 && !op->all) {
            snprintf(err, cap, "old_string matches %u times in %s. Include more surrounding lines to make it unique, or set "
                               "replace_all to change every occurrence", n, shown);
            break;
        }
        Vec<char> out = {};
        const char* s = text->data;
        const char* end = text->data + text->count;
        u32 done = 0;
        *first_line = 0;
        for (;;) {
            const char* hit = done < n ? find_bytes(s, (u32)(end - s), old_v.data, old_v.count) : nullptr;
            if (!hit) break;
            if (!done) *first_line = count_lines(text->data, (u32)(hit - text->data) + 1);
            buf_append(&out, s, (u32)(hit - s));
            buf_append(&out, new_v.data ? new_v.data : "", new_v.count);
            s = hit + old_v.count;
            ++done;
        }
        buf_append(&out, s, (u32)(end - s));
        if (!out.data) buf_append(&out, "", 0);
        vec_free(text);
        *text = out;
        *replaced = done;
        ok = true;
    } while (false);
    vec_free(&old_v);
    vec_free(&new_v);
    return ok;
}

static bool load_for_edit(const char* path, const char* shown, Vec<char>* text, TextFormat* fmt, ToolResult* out) {
    FsStat st;
    if (!fs_stat(path, &st)) { tres_error(out, "File not found: %s (use write to create a new file)", shown); return false; }
    if (st.is_dir) { tres_error(out, "%s is a directory", shown); return false; }
    Vec<char> raw = {};
    char err[512];
    if (!fs_read(path, &raw, EDIT_MAX, err, sizeof(err))) { vec_free(&raw); tres_error(out, "%s", err); return false; }
    if (text_is_binary(raw.data, raw.count)) { vec_free(&raw); tres_error(out, "%s is a binary file; it can't be edited as text", shown); return false; }
    const bool ok = text_decode(raw.data ? raw.data : "", raw.count, text, fmt);
    vec_free(&raw);
    if (!ok) { tres_error(out, "%s: can't decode the file", shown); return false; }
    if (fmt->crlf) text_to_lf(text);
    return true;
}

static bool save_file(ToolCtx* ctx, const char* path, const char* utf8, u32 len, const TextFormat* fmt, ToolResult* out) {
    char err[512];
    if (ctx->cp && !cp_before_write(ctx->cp, path, err, sizeof(err))) {
        tres_error(out, "Checkpoint failed, the file was not changed: %s", err);
        return false;
    }
    Vec<char> bytes = {};
    text_encode(utf8, len, fmt, &bytes);
    const bool ok = fs_write_atomic(path, bytes.data ? bytes.data : "", bytes.count, err, sizeof(err));
    vec_free(&bytes);
    if (!ok) { tres_error(out, "%s", err); return false; }
    tres_changed(out, path);
    return true;
}

static bool target_path(ToolCtx* ctx, const JsonDoc* a, u32 o, char* path, char* shown, ToolResult* out) {
    if (!tool_path(ctx, targ_path(a, o), false, path, PATH_CAP, out)) return false;
    tool_display_path(ctx, path, shown, PATH_CAP);
    return true;
}

// ---- write ----

static void run_write(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    char path[PATH_CAP], shown[PATH_CAP];
    if (!target_path(ctx, a, o, path, shown, out)) return;
    u32 len = 0;
    const char* content = targ_str(a, o, "content", &len);
    if (!content) { tres_error(out, "Missing required argument: content (string)"); return; }
    FsStat st;
    TextFormat fmt = {};
    const bool existed = fs_stat(path, &st);
    if (existed && st.is_dir) { tres_error(out, "%s is a directory", shown); return; }
    if (existed) {
        // Keep the existing file's encoding and line endings.
        Vec<char> raw = {}, text = {};
        char err[512];
        if (fs_read(path, &raw, EDIT_MAX, err, sizeof(err)) && !text_is_binary(raw.data, raw.count))
            text_decode(raw.data ? raw.data : "", raw.count, &text, &fmt);
        vec_free(&raw);
        vec_free(&text);
    }
    if ((fmt.enc == ENC_UTF8_BOM || fmt.enc == ENC_UTF16LE || fmt.enc == ENC_UTF16BE) && len >= 3 && !memcmp(content, "\xEF\xBB\xBF", 3)) {
        content += 3;
        len -= 3;
    }
    if (!save_file(ctx, path, content, len, &fmt, out)) return;
    tres_printf(out, "%s %s (%u lines%s).", existed ? "Wrote" : "Created", shown, count_lines(content, len), fmt.crlf ? ", CRLF line endings kept" : "");
}

// ---- edit ----

static bool read_op(const JsonDoc* a, u32 o, EditOp* op, ToolResult* out, const char* where) {
    op->old_s = targ_str(a, o, "old_string", &op->old_len);
    op->new_s = targ_str(a, o, "new_string", &op->new_len);
    op->all = targ_bool(a, o, "replace_all", false);
    if (!op->old_s || !op->new_s) {
        tres_error(out, "%sold_string and new_string (strings) are required", where);
        return false;
    }
    return true;
}

static void run_edit(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    char path[PATH_CAP], shown[PATH_CAP];
    if (!target_path(ctx, a, o, path, shown, out)) return;
    EditOp op;
    if (!read_op(a, o, &op, out, "")) return;
    Vec<char> text = {};
    TextFormat fmt;
    if (!load_for_edit(path, shown, &text, &fmt, out)) return;
    u32 replaced = 0, line = 0;
    char err[1024];
    if (!apply_edit(&text, fmt.crlf, &op, shown, &replaced, &line, err, sizeof(err))) {
        tres_error(out, "%s", err);
    } else if (save_file(ctx, path, text.data, text.count, &fmt, out)) {
        if (replaced == 1) tres_printf(out, "Edited %s: 1 replacement at line %u.", shown, line);
        else tres_printf(out, "Edited %s: %u replacements (first at line %u).", shown, replaced, line);
    }
    vec_free(&text);
}

static void run_multi_edit(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    char path[PATH_CAP], shown[PATH_CAP];
    if (!target_path(ctx, a, o, path, shown, out)) return;
    const u32 list = json_get(a, o, "edits");
    if (json_kind(a, list) != JSON_ARRAY || !a->nodes.data[list].count) { tres_error(out, "edits must be a non-empty array"); return; }
    if (a->nodes.data[list].count > MULTI_EDIT_MAX) { tres_error(out, "Too many edits (max %u per call)", MULTI_EDIT_MAX); return; }
    Vec<char> text = {};
    TextFormat fmt;
    if (!load_for_edit(path, shown, &text, &fmt, out)) return;
    u32 index = 0, total = 0;
    bool ok = true;
    for (u32 n = a->nodes.data[list].first; n != JSON_NONE && ok; n = a->nodes.data[n].next) {
        ++index;
        char where[64], err[1024];
        snprintf(where, sizeof(where), "Edit #%u: ", index);
        EditOp op;
        if (json_kind(a, n) != JSON_OBJECT) { tres_error(out, "Edit #%u is not an object. No changes were made", index); ok = false; break; }
        if (!read_op(a, n, &op, out, where)) { ok = false; break; }
        u32 replaced = 0, line = 0;
        if (!apply_edit(&text, fmt.crlf, &op, shown, &replaced, &line, err, sizeof(err))) {
            tres_error(out, "Edit #%u failed: %s. No changes were made (edits apply in order, to the result of the previous ones)", index, err);
            ok = false;
        }
        total += replaced;
    }
    if (ok && save_file(ctx, path, text.data, text.count, &fmt, out))
        tres_printf(out, "Edited %s: %u edits, %u replacements.", shown, index, total);
    vec_free(&text);
}

static const ToolDef s_write = {
    "write",
    "Writes a whole file: creates it (and missing parent folders) or replaces its entire content. For changes to an "
    "existing file prefer edit / multi_edit, which only send the changed part; read an existing file before "
    "overwriting it. The existing file's encoding (BOM, UTF-16) and CRLF line endings are kept. Don't create "
    "documentation or scratch files nobody asked for.",
    R"J({"type":"object","properties":{)J"
    R"J("path":{"type":"string","description":"File to write (absolute or relative to the project folder)"},)J"
    R"J("content":{"type":"string","description":"The complete new content of the file"}},)J"
    R"J("required":["path","content"]})J",
    TOOL_WRITES,
    "path",
    run_write,
};
TOOL_REGISTER(s_write);

static const ToolDef s_edit = {
    "edit",
    "Replaces exact text in a file. old_string must match the file exactly (whitespace and indentation included; "
    "don't include the line-number prefix from read) and must be unique in the file unless replace_all is true - "
    "include enough surrounding lines to make it unique. Fails without changing anything when old_string is not "
    "found or is ambiguous (the error says how many matches). Line endings are handled for you (CRLF files stay "
    "CRLF). Read the file first. Use multi_edit for several changes to one file.",
    R"J({"type":"object","properties":{)J"
    R"J("path":{"type":"string","description":"File to edit (absolute or relative to the project folder)"},)J"
    R"J("old_string":{"type":"string","description":"Exact text to replace"},)J"
    R"J("new_string":{"type":"string","description":"Replacement text (must differ from old_string)"},)J"
    R"J("replace_all":{"type":"boolean","description":"Replace every occurrence (default false)"}},)J"
    R"J("required":["path","old_string","new_string"]})J",
    TOOL_WRITES,
    "path",
    run_edit,
};
TOOL_REGISTER(s_edit);

static const ToolDef s_multi_edit = {
    "multi_edit",
    "Applies several exact-text replacements to one file in order, atomically: each edit works on the result of the "
    "previous one, and if any edit fails (text not found / not unique) none are applied. Same rules per edit as the "
    "edit tool. Prefer this over several edit calls on the same file.",
    R"J({"type":"object","properties":{)J"
    R"J("path":{"type":"string","description":"File to edit (absolute or relative to the project folder)"},)J"
    R"J("edits":{"type":"array","description":"Edits applied in order","items":{"type":"object","properties":{)J"
    R"J("old_string":{"type":"string","description":"Exact text to replace"},)J"
    R"J("new_string":{"type":"string","description":"Replacement text"},)J"
    R"J("replace_all":{"type":"boolean","description":"Replace every occurrence (default false)"}},)J"
    R"J("required":["old_string","new_string"]}}},)J"
    R"J("required":["path","edits"]})J",
    TOOL_WRITES,
    "path",
    run_multi_edit,
};
TOOL_REGISTER(s_multi_edit);
