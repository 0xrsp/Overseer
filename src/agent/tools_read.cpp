// read: text files with line numbers (streamed, capped), images and PDFs as base64 attachments.
#include "agent/fsutil.h"
#include "agent/tool.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 READ_DEFAULT_LIMIT = 2000;
constexpr u32 READ_MAX_LIMIT = 20000;
constexpr u32 READ_TEXT_CAP = 256 * 1024;       // output bytes per call
constexpr u32 READ_LINE_CAP = 2000;             // chars shown per line
constexpr u64 READ_COUNT_CAP = 64 * MiB;        // keep counting lines past the shown range up to this many bytes
constexpr u64 IMAGE_MAX = 3932160;              // 3.75 MB raw (5 MB base64)
constexpr u64 PDF_MAX = 10 * MiB;
constexpr u64 UTF16_MAX = 32 * MiB;
constexpr u32 CHUNK = 64 * 1024;

// Lines from a file (chunked) or from memory. Lines longer than the buffer come back cut, with their full length.
struct LineReader {
    FsFile f;
    char* buf;
    u32 cap, start, end;
    bool eof, file_mode;
    u64 consumed;
};

struct Line {
    const char* s;
    u32 len;        // bytes available in s
    u64 full_len;   // real length of the line
};
}  // namespace

static bool lr_fill(LineReader* r) {
    if (r->eof || !r->file_mode) return false;
    if (r->start) {
        memmove(r->buf, r->buf + r->start, r->end - r->start);
        r->end -= r->start;
        r->start = 0;
    }
    const u32 got = fs_read_some(&r->f, r->buf + r->end, r->cap - r->end);
    if (!got) { r->eof = true; return false; }
    r->end += got;
    return true;
}

static bool lr_next(LineReader* r, Line* line) {
    for (;;) {
        char* nl = (char*)memchr(r->buf + r->start, '\n', r->end - r->start);
        if (nl) {
            line->s = r->buf + r->start;
            line->len = (u32)(nl - line->s);
            if (line->len && line->s[line->len - 1] == '\r') --line->len;
            line->full_len = line->len;
            r->consumed += (u64)(nl - (r->buf + r->start)) + 1;
            r->start = (u32)(nl - r->buf) + 1;
            return true;
        }
        if (r->file_mode && r->start == 0 && r->end == r->cap) {
            // Longer than the buffer: hand out the first part, skip the rest of the line.
            line->s = r->buf;
            line->len = READ_LINE_CAP + 8 < r->cap ? READ_LINE_CAP + 8 : r->cap;
            u64 full = r->end;
            r->start = r->end = 0;
            static thread_local char skip[CHUNK / 2];   // head (<= READ_LINE_CAP + 8) + remainder fits in buf
            for (;;) {
                const u32 got = fs_read_some(&r->f, skip, sizeof(skip));
                if (!got) { r->eof = true; break; }
                const char* q = (const char*)memchr(skip, '\n', got);
                if (q) {
                    full += (u64)(q - skip);
                    const u32 rest = got - (u32)(q - skip) - 1;
                    // Keep the head in buf[0..len) and the remainder after it.
                    memcpy(r->buf + line->len, q + 1, rest);
                    r->start = line->len;
                    r->end = line->len + rest;
                    break;
                }
                full += got;
            }
            line->full_len = full;
            r->consumed += full + 1;
            return true;
        }
        if (!lr_fill(r)) {
            if (r->start < r->end) {    // last line without a newline
                line->s = r->buf + r->start;
                line->len = r->end - r->start;
                if (line->len && line->s[line->len - 1] == '\r') --line->len;
                line->full_len = line->len;
                r->consumed += r->end - r->start;
                r->start = r->end;
                return true;
            }
            return false;
        }
    }
}

static const char* sniff_media(const u8* b, u32 n) {
    if (n >= 8 && !memcmp(b, "\x89PNG\r\n\x1a\n", 8)) return "image/png";
    if (n >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return "image/jpeg";
    if (n >= 6 && (!memcmp(b, "GIF87a", 6) || !memcmp(b, "GIF89a", 6))) return "image/gif";
    if (n >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WEBP", 4)) return "image/webp";
    if (n >= 5 && !memcmp(b, "%PDF-", 5)) return "application/pdf";
    return nullptr;
}

static void read_media(ToolCtx* ctx, const char* path, const char* shown, const char* mime, u64 size, ToolResult* out) {
    const bool pdf = !strcmp(mime, "application/pdf");
    const u64 max = pdf ? PDF_MAX : IMAGE_MAX;
    if (size > max) {
        tres_error(out, "%s is too large to attach (%llu KB, limit %llu KB)%s", shown, (unsigned long long)(size / 1024),
                   (unsigned long long)(max / 1024), pdf ? "" : ". Downscale it first (e.g. with python) and read the copy");
        return;
    }
    Vec<char> data = {};
    char err[512];
    if (!fs_read(path, &data, max, err, sizeof(err))) {
        vec_free(&data);
        tres_error(out, "%s", err);
        return;
    }
    base64_encode(data.data, data.count, &out->image_b64);
    str_copy(out->image_mime, sizeof(out->image_mime), mime);
    tres_printf(out, "%s: %s, %llu KB (attached)", shown, pdf ? "PDF document" : "image", (unsigned long long)((size + 1023) / 1024));
    vec_free(&data);
    (void)ctx;
}

static void append_line(ToolResult* out, u64 ln, const Line* line) {
    tres_printf(out, "%6llu\t", (unsigned long long)ln);
    u32 n = line->len;
    const bool cut = line->full_len > READ_LINE_CAP;
    if (n > READ_LINE_CAP) {
        n = READ_LINE_CAP;
        while (n && ((u8)line->s[n] & 0xC0) == 0x80) --n;
    }
    tres_append(out, line->s, n);
    if (cut) tres_printf(out, " ... [line truncated, %llu chars total]", (unsigned long long)line->full_len);
    tres_append(out, "\n", 1);
}

static void run_read(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    char path[PATH_CAP], shown[PATH_CAP];
    if (!tool_path(ctx, targ_path(a, o), false, path, PATH_CAP, out)) return;
    tool_display_path(ctx, path, shown, PATH_CAP);
    FsStat st;
    if (!fs_stat(path, &st)) { tres_error(out, "File not found: %s", shown); return; }
    if (st.is_dir) { tres_error(out, "%s is a directory: use list (or glob) to see its contents", shown); return; }
    u64 offset = 1, limit = READ_DEFAULT_LIMIT;
    if (targ_has(a, o, "offset") && !targ_u64(a, o, "offset", &offset)) { tres_error(out, "offset must be a line number (1-based)"); return; }
    if (targ_has(a, o, "limit") && (!targ_u64(a, o, "limit", &limit) || !limit)) { tres_error(out, "limit must be a positive number of lines"); return; }
    if (offset == 0) offset = 1;
    if (limit > READ_MAX_LIMIT) limit = READ_MAX_LIMIT;

    LineReader r = {};
    char err[512];
    if (!fs_open_read(path, &r.f, err, sizeof(err))) { tres_error(out, "%s", err); return; }
    char* buf = (char*)malloc(CHUNK);
    Vec<char> mem = {};
    if (!buf) { fs_close(&r.f); tres_error(out, "out of memory"); return; }
    r.buf = buf;
    r.cap = CHUNK;
    r.file_mode = true;
    const u32 head = fs_read_some(&r.f, buf, CHUNK);
    r.end = head;
    const char* mime = sniff_media((const u8*)buf, head);
    if (mime) {
        fs_close(&r.f);
        free(buf);
        read_media(ctx, path, shown, mime, st.size, out);
        return;
    }
    if (text_is_binary(buf, head)) {
        fs_close(&r.f);
        free(buf);
        tres_error(out, "%s looks like a binary file (%llu bytes); not shown. Use the shell (e.g. xxd | head) to inspect it", shown,
                   (unsigned long long)st.size);
        return;
    }
    const u8* b = (const u8*)buf;
    if (head >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) {
        fs_close(&r.f);
        Vec<char> raw = {};
        TextFormat fmt;
        if (!fs_read(path, &raw, UTF16_MAX, err, sizeof(err)) || !text_decode(raw.data, raw.count, &mem, &fmt)) {
            vec_free(&raw);
            free(buf);
            tres_error(out, "%s", err[0] ? err : "can't decode the UTF-16 file");
            return;
        }
        vec_free(&raw);
        r.file_mode = false;
        r.buf = mem.data;
        r.cap = r.end = mem.count;
        r.start = 0;
        r.eof = true;
    } else if (head >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) {
        r.start = 3;
    }

    u64 ln = 0, shown_first = 0, shown_last = 0, shown_count = 0;
    bool more = false, capped = false, counted_all = true;
    Line line;
    while (lr_next(&r, &line)) {
        ++ln;
        if (ln < offset) continue;
        if (!more) {
            const u32 cost = (line.len < READ_LINE_CAP ? line.len : READ_LINE_CAP) + 64;
            if (shown_count == limit) {
                more = true;
            } else if (out->text.count + cost > READ_TEXT_CAP) {
                more = capped = true;
            } else {
                append_line(out, ln, &line);
                if (!shown_first) shown_first = ln;
                shown_last = ln;
                ++shown_count;
                continue;
            }
        }
        // Past the shown range: only count lines (bounded) for the summary.
        if (r.consumed > READ_COUNT_CAP || tool_cancelled(ctx)) { counted_all = false; break; }
    }
    fs_close(&r.f);
    free(buf);
    vec_free(&mem);

    if (!ln) { tres_printf(out, "(%s is empty)", shown); return; }
    if (!shown_first) {
        tres_printf(out, "(%s has only %llu lines; offset %llu is past the end)", shown, (unsigned long long)ln, (unsigned long long)offset);
        return;
    }
    if (more || shown_first > 1) {
        char total[64];
        if (counted_all) snprintf(total, sizeof(total), "%llu", (unsigned long long)ln);
        else snprintf(total, sizeof(total), "more than %llu", (unsigned long long)ln);
        tres_printf(out, "\n(Showing lines %llu-%llu of %s%s.%s)", (unsigned long long)shown_first, (unsigned long long)shown_last, total,
                    capped ? "; output size limit reached" : "",
                    more ? " Use offset / limit to read further." : "");
    }
}

static const ToolDef s_read = {
    "read",
    "Reads a file from the project. Text comes back with line numbers (\"     1\\tcode\"; the number and tab are not "
    "part of the file). By default up to 2000 lines from the start; use offset (1-based line) and limit for long files. "
    "Lines longer than 2000 characters are cut, and one call returns at most ~256 KB of text.\n"
    "Images (png, jpg, gif, webp) are attached so you can see them; PDFs are attached as documents. Binary files are "
    "refused. Paths may be absolute or relative to the project folder. Read files before editing them, and prefer "
    "reading several likely-relevant files in parallel over guessing.",
    R"J({"type":"object","properties":{)J"
    R"J("path":{"type":"string","description":"File to read (absolute or relative to the project folder)"},)J"
    R"J("offset":{"type":"integer","description":"1-based line number to start at"},)J"
    R"J("limit":{"type":"integer","description":"Maximum number of lines to return (default 2000)"}},)J"
    R"J("required":["path"]})J",
    TOOL_READONLY,
    "path",
    run_read,
};
TOOL_REGISTER(s_read);
