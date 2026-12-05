#include "test.h"
#include "text/ade_show.h"
#include <stdio.h>
#include <string.h>

TEST(test_show_one_line, "text: notification text is one clean bounded line") {
    char out[64];
    CHECK(show_one_line("  build\r\n done\t ok  ", 100, out, sizeof(out)) == 13 && !strcmp(out, "build done ok"));
    // Control and hidden characters dropped (ESC, bidi override, zero-width space), invalid UTF-8 too.
    CHECK(show_one_line("a\x1b[31mb\xE2\x80\xAE" "c\xE2\x80\x8B" "d\xFF", 100, out, sizeof(out)) > 0);
    CHECKF(!strcmp(out, "a[31mbcd"), "got \"%s\"", out);
    CHECK(show_one_line(nullptr, 10, out, sizeof(out)) == 0 && !out[0]);
    CHECK(show_one_line(" \n\t ", 10, out, sizeof(out)) == 0 && !out[0]);
    // Cut with "..." on a character boundary: "é" is 2 bytes.
    CHECK(show_one_line("abcdefghij", 8, out, sizeof(out)) == 8 && !strcmp(out, "abcde..."));
    show_one_line("\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", 6, out, sizeof(out));
    CHECKF(!strcmp(out, "\xC3\xA9..."), "got \"%s\"", out);
    // Small output buffer: still terminated, never longer than cap - 1.
    char tiny[6];
    CHECK(show_one_line("hello world", 100, tiny, sizeof(tiny)) <= 5 && strlen(tiny) <= 5);
    // Very long input is bounded.
    static char big[10000];
    memset(big, 'x', sizeof(big) - 1);
    CHECK(show_one_line(big, 200, out, sizeof(out)) == 63 && strlen(out) == 63);
}

TEST(test_show_file_kind, "text: open_file types (documents / images only, never runnable)") {
    CHECK(show_file_kind("C:\\p\\notes.md") == SHOW_DOCUMENT);
    CHECK(show_file_kind("C:\\p\\src\\main.CPP") == SHOW_DOCUMENT);
    CHECK(show_file_kind("C:\\p\\lib.rs") == SHOW_DOCUMENT);
    CHECK(show_file_kind("C:\\p\\report.pdf") == SHOW_DOCUMENT);
    CHECK(show_file_kind("C:\\p\\shot.png") == SHOW_IMAGE);
    CHECK(show_file_kind("C:\\p\\photo.JPEG") == SHOW_IMAGE);
    static const char* const REFUSED[] = {
        "C:\\p\\a.exe", "C:\\p\\a.com", "C:\\p\\a.bat", "C:\\p\\a.cmd", "C:\\p\\a.ps1", "C:\\p\\a.psm1", "C:\\p\\a.vbs",
        "C:\\p\\a.vbe", "C:\\p\\a.js", "C:\\p\\a.jse", "C:\\p\\a.wsf", "C:\\p\\a.wsh", "C:\\p\\a.hta", "C:\\p\\a.msi",
        "C:\\p\\a.msp", "C:\\p\\a.scr", "C:\\p\\a.lnk", "C:\\p\\a.url", "C:\\p\\a.reg", "C:\\p\\a.cpl", "C:\\p\\a.jar",
        "C:\\p\\a.application", "C:\\p\\a.appref-ms", "C:\\p\\a.py", "C:\\p\\a.sh", "C:\\p\\a.html", "C:\\p\\a.svg",
        "C:\\p\\a.xml", "C:\\p\\a.docm", "C:\\p\\Makefile", "C:\\p\\a.", "C:\\p\\a.txt.", "C:\\p\\a.txt ",
        "C:\\p\\a.{3050f4d8-98b5-11cf-bb82-00aa00bdce0b}", "C:\\p.txt\\noext", "", "C:\\p\\a.weird",
        "C:\\p\\a.csv", "C:\\p\\a.sln", "C:\\p\\a.vcxproj",
    };
    for (const char* p : REFUSED) CHECKF(show_file_kind(p) == SHOW_REFUSE, "%s not refused", p);
    CHECK(show_file_kind(nullptr) == SHOW_REFUSE);
}

static bool has(const Vec<char>* v, const char* s) {
    const u32 n = (u32)strlen(s);
    for (u32 i = 0; i + n <= v->count; ++i)
        if (!memcmp(v->data + i, s, n)) return true;
    return false;
}

TEST(test_show_diff_text, "text: bounded unified diff text of a changed file") {
    const char* a = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n";
    const char* b = "1\n2\n3\n4\nfive\n6\n7\n8\n9\n10\n";
    Vec<char> out = {};
    bool cut = true;
    CHECK(show_diff_text("src/x.txt", a, (u32)strlen(a), true, b, (u32)strlen(b), true, 10000, &out, &cut) && !cut);
    vec_push(&out, '\0');
    CHECKF(!strcmp(out.data, "--- src/x.txt\n+++ src/x.txt\n@@ -2,7 +2,7 @@\n 2\n 3\n 4\n-5\n+five\n 6\n 7\n 8\n"), "got:\n%s", out.data);

    // Created / deleted files: /dev/null on the missing side.
    out.count = 0;
    CHECK(show_diff_text("new.txt", nullptr, 0, false, "x\ny\n", 4, true, 10000, &out, &cut) && !cut);
    CHECK(has(&out, "--- /dev/null\n+++ new.txt\n@@ -0,0 +1,2 @@\n+x\n+y\n"));
    out.count = 0;
    CHECK(show_diff_text("old.txt", "x\n", 2, true, nullptr, 0, false, 10000, &out, &cut) && !cut);
    CHECK(has(&out, "--- old.txt\n+++ /dev/null\n") && has(&out, "-x\n"));

    // Budget: cut at a line, a note with the count of the lines left out; never far over the budget.
    static char big[64 * 1024];
    u32 n = 0;
    for (u32 i = 0; i < 2000; ++i) n += (u32)snprintf(big + n, sizeof(big) - n, "line %u\n", i);
    out.count = 0;
    CHECK(show_diff_text("big.txt", nullptr, 0, false, big, n, true, 500, &out, &cut) && cut);
    CHECKF(out.count <= 500 + 64, "%u bytes", out.count);
    CHECK(has(&out, "... (diff cut: ") && has(&out, "+line 0\n"));
    // One huge line is cut inside it, at a character boundary.
    static char wide[3000];
    for (u32 i = 0; i + 2 < sizeof(wide); i += 2) memcpy(wide + i, "\xC3\xA9", 2);
    wide[sizeof(wide) - 2] = '\n';
    out.count = 0;
    CHECK(show_diff_text("w.txt", nullptr, 0, false, wide, (u32)strlen(wide), true, 200, &out, &cut) && cut);
    CHECK(out.count <= 200 + 64 && has(&out, "...\n"));
    bool split = false;
    for (u32 i = 0; i + 4 < out.count; ++i)
        if (!memcmp(out.data + i, "...\n", 4)) split = i > 0 && (u8)out.data[i - 1] == 0xC3;
    CHECK(!split);
    vec_free(&out);
}
