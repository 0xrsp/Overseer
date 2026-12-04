// Prompt attachments from files / pasted content (agent/attach.h).
#include "agent/attach.h"
#include "agent/fsutil.h"
#include "core/json.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

static const char* base_name(const char* path) {
    const char* b = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') b = p + 1;
    return b;
}

static void size_text(char* out, u32 cap, u64 n) {
    if (n < 1024) snprintf(out, cap, "%llu bytes", (unsigned long long)n);
    else if (n < 1024 * 1024) snprintf(out, cap, "%.1f KB", n / 1024.0);
    else snprintf(out, cap, "%.1f MB", n / (1024.0 * 1024.0));
}

static void begin(AttachFile* a, u8 kind, const char* name, const char* mime) {
    attach_free(a);
    a->kind = kind;
    str_copy(a->name, sizeof(a->name), name && name[0] ? name : "attachment");
    str_copy(a->mime, sizeof(a->mime), mime);
}

u32 attach_count_lines(const char* text, u32 len) {
    if (!len) return 0;
    u32 n = 1;
    for (u32 i = 0; i < len; ++i) n += text[i] == '\n' && i + 1 < len;
    return n;
}

bool attach_paste_is_long(const char* text, u32 len) {
    return len >= ATTACH_PASTE_BYTES || attach_count_lines(text, len) >= ATTACH_PASTE_LINES;
}

void attach_free(AttachFile* a) {
    vec_free(&a->data);
    *a = {};
}

Attachment attach_view(const AttachFile* a) {
    Attachment v = {};
    v.mime = a->mime;
    v.name = a->name;
    if (a->kind == ATTK_IMAGE || a->kind == ATTK_PDF) v.data_b64 = a->data.data;
    else v.text = a->data.data ? a->data.data : "";
    return v;
}

// A note instead of the content: the path, for agents that can read it with their tools.
static void make_ref(AttachFile* a, const char* path, const char* what, u64 size, bool folder = false) {
    begin(a, ATTK_REF, base_name(path), folder ? ATTACH_MIME_FOLDER : "application/octet-stream");
    str_copy(a->path, sizeof(a->path), path);
    a->bytes = size;
    buf_printf(&a->data, "(%s, not included here.) Path: %s", what, path);
}

bool attach_media(const char* name, const void* data, u32 len, AttachFile* out, char* err, u32 cap) {
    const char* mime = media_sniff(data, len);
    if (!mime) {
        snprintf(err, cap, "%s isn't a PNG, JPEG, GIF, WebP or PDF", name);
        return false;
    }
    const bool pdf = !strcmp(mime, "application/pdf");
    const u64 max = pdf ? MEDIA_PDF_MAX : MEDIA_IMAGE_MAX;
    if (len > max) {
        char sz[32], lim[32];
        size_text(sz, sizeof(sz), len);
        size_text(lim, sizeof(lim), max);
        snprintf(err, cap, "%s is too large to attach (%s, limit %s)", name, sz, lim);
        return false;
    }
    begin(out, pdf ? ATTK_PDF : ATTK_IMAGE, name, mime);
    base64_encode(data, len, &out->data);
    out->bytes = len;
    if (!out->data.data) {
        snprintf(err, cap, "out of memory");
        attach_free(out);
        return false;
    }
    return true;
}

bool attach_text(const char* name, const char* text, u32 len, AttachFile* out, char* err, u32 cap) {
    if (!len) {
        snprintf(err, cap, "%s is empty", name);
        return false;
    }
    if (len > ATTACH_TEXT_MAX) {
        snprintf(err, cap, "%s is too large to attach (limit %u KB)", name, (u32)(ATTACH_TEXT_MAX / 1024));
        return false;
    }
    begin(out, ATTK_TEXT, name, "text/plain");
    buf_append(&out->data, text, len);      // NUL-terminated
    if (!out->data.data) {
        snprintf(err, cap, "out of memory");
        attach_free(out);
        return false;
    }
    text_to_lf(&out->data);
    out->bytes = len;
    out->lines = attach_count_lines(out->data.data, out->data.count);
    return true;
}

u8 attach_load(const char* path, AttachFile* out, char* err, u32 cap) {
    const char* name = base_name(path);
    FsStat st = {};
    if (!fs_stat(path, &st) || !st.exists) {
        snprintf(err, cap, "%s: file not found", name);
        return ATTL_ERROR;
    }
    if (st.is_dir) {
        make_ref(out, path, "Folder", 0, true);
        return ATTL_OK;
    }
    FsFile f = {};
    if (!fs_open_read(path, &f, err, cap)) return ATTL_ERROR;
    char head[8192];
    const u32 got = fs_read_some(&f, head, sizeof(head));
    fs_close(&f);
    char sz[32];
    size_text(sz, sizeof(sz), st.size);
    if (const char* mime = media_sniff(head, got)) {
        const bool pdf = !strcmp(mime, "application/pdf");
        if (!pdf && st.size > MEDIA_IMAGE_MAX) {
            snprintf(err, cap, "%s is too large to attach (%s)", name, sz);
            return ATTL_IMAGE_TOO_LARGE;
        }
        if (pdf && st.size > MEDIA_PDF_MAX) {
            make_ref(out, path, "PDF too large to attach", st.size);
            return ATTL_OK;
        }
        Vec<char> raw = {};
        const bool ok = fs_read(path, &raw, pdf ? MEDIA_PDF_MAX : MEDIA_IMAGE_MAX, err, cap) && attach_media(name, raw.data, raw.count, out, err, cap);
        vec_free(&raw);
        if (!ok) return ATTL_ERROR;
        str_copy(out->path, sizeof(out->path), path);
        return ATTL_OK;
    }
    if (text_is_binary(head, got)) {
        char what[64];
        snprintf(what, sizeof(what), "Binary file, %s", sz);
        make_ref(out, path, what, st.size);
        return ATTL_OK;
    }
    if (st.size > ATTACH_TEXT_MAX * 2) {    // UTF-16 files shrink when decoded; anything bigger can't fit
        char what[64];
        snprintf(what, sizeof(what), "Text file too large to attach, %s", sz);
        make_ref(out, path, what, st.size);
        return ATTL_OK;
    }
    Vec<char> raw = {}, text = {};
    TextFormat fmt = {};
    bool ok = fs_read(path, &raw, ATTACH_TEXT_MAX * 2, err, cap);
    if (ok && !text_decode(raw.data, raw.count, &text, &fmt)) {
        snprintf(err, cap, "%s: can't decode the text", name);
        ok = false;
    }
    vec_free(&raw);
    if (ok && text.count > ATTACH_TEXT_MAX) {
        char what[64];
        snprintf(what, sizeof(what), "Text file too large to attach, %s", sz);
        make_ref(out, path, what, st.size);
    } else if (ok && !text.count) {
        begin(out, ATTK_TEXT, name, "text/plain");
        buf_printf(&out->data, "(empty file)");
    } else if (ok) {
        ok = attach_text(name, text.data, text.count, out, err, cap);
    }
    if (ok) str_copy(out->path, sizeof(out->path), path);
    vec_free(&text);
    return ok ? ATTL_OK : ATTL_ERROR;
}
