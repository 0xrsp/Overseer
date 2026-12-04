// Prompt attachments (agent/attach.h): file kinds, limits, pasted text.
#include "agent/attach.h"
#include "agent/fsutil.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

static const char* write_file(const char* name, const void* data, u32 len, char* buf, u32 cap) {
    const char* path = test_temp_path8(name, buf, cap);
    char err[256];
    CHECKF(fs_write_atomic(path, data, len, err, sizeof(err)), "%s", err);
    return path;
}

TEST(test_attach_text_file, "attach: text file becomes LF text with a line count") {
    char buf[1024], err[256] = "";
    const char body[] = "line one\r\nline two\r\nline three";
    const char* path = write_file("notes.md", body, sizeof(body) - 1, buf, sizeof(buf));
    AttachFile a = {};
    CHECKF(attach_load(path, &a, err, sizeof(err)) == ATTL_OK, "%s", err);
    CHECK(a.kind == ATTK_TEXT && !strcmp(a.name, "notes.md") && !strcmp(a.mime, "text/plain"));
    CHECK(a.data.data && !strcmp(a.data.data, "line one\nline two\nline three"));
    CHECK(a.lines == 3);
    const Attachment v = attach_view(&a);
    CHECK(v.text == a.data.data && !v.data_b64 && !strcmp(v.name, "notes.md"));
    attach_free(&a);
}

TEST(test_attach_utf16_and_empty, "attach: UTF-16 text decodes, empty files attach as a note") {
    char buf[1024], err[256] = "";
    const char u16[] = "\xFF\xFEh\0i\0";
    AttachFile a = {};
    CHECKF(attach_load(write_file("u16.txt", u16, sizeof(u16) - 1, buf, sizeof(buf)), &a, err, sizeof(err)) == ATTL_OK, "%s", err);
    CHECK(a.kind == ATTK_TEXT && a.data.data && !strcmp(a.data.data, "hi"));
    CHECK(attach_load(write_file("empty.txt", "", 0, buf, sizeof(buf)), &a, err, sizeof(err)) == ATTL_OK);
    CHECK(a.kind == ATTK_TEXT && a.data.data && strstr(a.data.data, "empty"));
    attach_free(&a);
}

TEST(test_attach_media, "attach: PNG / PDF become base64 media, sniffed not by extension") {
    char buf[1024], err[256] = "";
    const char png[] = "\x89PNG\r\n\x1a\n0123456789";
    AttachFile a = {};
    CHECKF(attach_load(write_file("shot.dat", png, sizeof(png) - 1, buf, sizeof(buf)), &a, err, sizeof(err)) == ATTL_OK, "%s", err);
    CHECK(a.kind == ATTK_IMAGE && !strcmp(a.mime, "image/png") && a.bytes == sizeof(png) - 1);
    Vec<char> b64 = {};
    base64_encode(png, sizeof(png) - 1, &b64);
    CHECK(a.data.data && b64.data && !strcmp(a.data.data, b64.data));
    const Attachment v = attach_view(&a);
    CHECK(v.data_b64 == a.data.data && !v.text);
    const char pdf[] = "%PDF-1.7\n...";
    CHECK(attach_load(write_file("doc.pdf", pdf, sizeof(pdf) - 1, buf, sizeof(buf)), &a, err, sizeof(err)) == ATTL_OK);
    CHECK(a.kind == ATTK_PDF && !strcmp(a.mime, "application/pdf"));
    CHECK(!attach_media("x.bin", "nope", 4, &a, err, sizeof(err)) && strstr(err, "x.bin"));
    vec_free(&b64);
    attach_free(&a);
}

TEST(test_attach_large_image, "attach: an oversized image asks for a downscale") {
    char buf[1024], err[256] = "";
    const u32 n = (u32)MEDIA_IMAGE_MAX + 16;
    char* big = (char*)calloc(n, 1);
    CHECK(big != nullptr);
    if (!big) return;
    memcpy(big, "\xFF\xD8\xFF\xE0", 4);
    AttachFile a = {};
    CHECK(attach_load(write_file("big.jpg", big, n, buf, sizeof(buf)), &a, err, sizeof(err)) == ATTL_IMAGE_TOO_LARGE);
    CHECK(!attach_media("big.jpg", big, n, &a, err, sizeof(err)) && strstr(err, "too large"));
    free(big);
    attach_free(&a);
}

TEST(test_attach_refs, "attach: binary files and folders become a note with the path") {
    char buf[1024], dir[1024], err[256] = "";
    const char bin[] = "MZ\0\0\x01\x02\x03";
    AttachFile a = {};
    const char* path = write_file("tool.exe", bin, sizeof(bin) - 1, buf, sizeof(buf));
    CHECK(attach_load(path, &a, err, sizeof(err)) == ATTL_OK);
    CHECK(a.kind == ATTK_REF && a.data.data && strstr(a.data.data, path) && strstr(a.data.data, "Binary"));
    CHECK(attach_view(&a).text == a.data.data);
    const char* folder = test_temp_path8("", dir, sizeof(dir));
    CHECK(attach_load(folder, &a, err, sizeof(err)) == ATTL_OK && a.kind == ATTK_REF && strstr(a.data.data, "Folder"));
    CHECK(attach_load(test_temp_path8("missing.txt", buf, sizeof(buf)), &a, err, sizeof(err)) == ATTL_ERROR && strstr(err, "missing.txt"));
    attach_free(&a);
}

TEST(test_attach_paste, "attach: long pasted text becomes an attachment") {
    CHECK(!attach_paste_is_long("short", 5));
    Vec<char> lines = {};
    for (u32 i = 0; i < ATTACH_PASTE_LINES; ++i) vec_append(&lines, "x\n", 2);
    CHECK(attach_paste_is_long(lines.data, lines.count));
    CHECK(!attach_paste_is_long(lines.data, 2 * (ATTACH_PASTE_LINES - 2)));
    Vec<char> wide = {};
    for (u32 i = 0; i < ATTACH_PASTE_BYTES; ++i) vec_push(&wide, 'y');
    CHECK(attach_paste_is_long(wide.data, wide.count));
    CHECK(attach_count_lines("a\nb\n", 4) == 2 && attach_count_lines("a\nb", 3) == 2 && attach_count_lines("", 0) == 0);

    char err[256] = "";
    AttachFile a = {};
    CHECK(attach_text("Pasted text 1.txt", "a\r\nb", 4, &a, err, sizeof(err)));
    CHECK(a.kind == ATTK_TEXT && !strcmp(a.data.data, "a\nb") && a.lines == 2);
    CHECK(!attach_text("e.txt", "", 0, &a, err, sizeof(err)));
    vec_free(&lines);
    vec_free(&wide);
    attach_free(&a);
}

TEST(test_base64_decode, "attach: base64 decodes back, line breaks skipped, junk rejected") {
    const char raw[] = "\x89PNG\r\n\x1a\n any bytes \xFF\x00!";
    Vec<char> b64 = {}, back = {};
    for (u32 n = 0; n < sizeof(raw); ++n) {     // every padding case
        base64_encode(raw, n, &b64);
        CHECK(base64_decode(b64.data, b64.count, &back) && back.count == n && !memcmp(back.data, raw, n));
    }
    CHECK(base64_decode("aGVs\r\nbG8", 9, &back) && back.count == 5 && !memcmp(back.data, "hello", 5));
    CHECK(!base64_decode("aGVs*bG8", 8, &back));
    CHECK(!base64_decode("aGVsbG8=x", 9, &back));
    CHECK(!base64_decode("aGVsb", 5, &back));
    vec_free(&b64);
    vec_free(&back);
}
