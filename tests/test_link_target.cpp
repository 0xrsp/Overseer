// Markdown link destinations in model output (text/link_target.h).
#include "test.h"
#include "zc/str.h"
#include "text/link_target.h"
#include <string.h>

static u8 target(const char* url, const char* base, char* out) { return link_target(url, (u32)strlen(url), base, out, PATH_CAP); }

TEST(test_link_target_web, "link target: web and mail links") {
    char out[PATH_CAP];
    static const char* const WEB[] = { "https://example.com/a?b#c", "http://localhost:8080/", "HTTPS://X.Y", "mailto:a@b.c" };
    for (const char* u : WEB) {
        CHECKF(target(u, "C:\\p", out) == LINK_WEB, "%s", u);
        CHECKF(!strcmp(out, u), "%s -> %s", u, out);
    }
    static const char* const NONE[] = {
        "javascript:alert(1)", "ms-settings:display", "vscode://file/C:/x", "search-ms:query=x", "https://", "http://a b",
        "\\\\server\\share\\a.png", "//server/share/a.png", "file://server/share/a.png", "%5C%5Cserver%5Cshare%5Ca.png",
        "\\\\.\\pipe\\x", "#section", "", "a\x01.png", "C:x.png", "C:\\p\\a.txt:evil.exe",
    };
    for (const char* u : NONE) CHECKF(target(u, "C:\\p", out) == LINK_NONE, "%s -> %s", u, out);
}

TEST(test_sec_link_target_web_chars, "sec link target: web / mail links the shell could split are refused") {
    char out[PATH_CAP];
    // What a browser's or mail program's command line could split on, or a host that isn't one.
    static const char* const NONE[] = {
        "https://a.com/\"x", "https://a.com/<x>", "https://a.com/a^b", "https://a.com/a|b", "https://a.com/a`b",
        "https://a.com/{x}", "https://a.com\\x", "https://a.com/a\tb", "https://a.com/\x7F", "https://@evil.com",
        "https://-x.com", "https:///x", "mailto:", "mailto:a b@c.d", "mailto:a@b.c\" /x", "mailto:a<b@c.d",
        "mailto:a|b@c.d",
    };
    for (const char* u : NONE) CHECKF(target(u, "C:\\p", out) == LINK_NONE && !out[0], "%s -> %s", u, out);
    // Non-ASCII is passed on as UTF-8 escapes (the browser decodes them), so only ASCII reaches the shell.
    CHECK(target("https://de.wikipedia.org/wiki/M\xC3\xBCller", "C:\\p", out) == LINK_WEB);
    CHECKF(!strcmp(out, "https://de.wikipedia.org/wiki/M%C3%BCller"), "%s", out);
    CHECK(target("https://a.com/\xE2\x80\xAEgpj.exe", "C:\\p", out) == LINK_WEB);      // RLO shows as an escape
    CHECKF(!strcmp(out, "https://a.com/%E2%80%AEgpj.exe"), "%s", out);
    CHECK(target("mailto:j\xC3\xB6rg@b.c", "C:\\p", out) == LINK_WEB);
    CHECKF(!strcmp(out, "mailto:j%C3%B6rg@b.c"), "%s", out);
}

TEST(test_link_target_files, "link target: file paths") {
    char out[PATH_CAP];
    static const char* const CASES[][3] = {
        { "file:///C:/a%20b/c.png", "C:\\p", "C:\\a b\\c.png" },
        { "file:///C:/x/y.png#frag", "", "C:\\x\\y.png" },
        { "C:\\x\\y.png", nullptr, "C:\\x\\y.png" },
        { "C:/x/y.png", nullptr, "C:\\x\\y.png" },
        { "/C:/x/y.png", nullptr, "C:\\x\\y.png" },
        { "src/a.cpp", "C:\\p", "C:\\p\\src\\a.cpp" },
        { "./src/a.cpp", "C:\\p", "C:\\p\\src\\a.cpp" },
        { "/src/a.cpp", "C:\\p", "C:\\p\\src\\a.cpp" },
        { "src/a.cpp#L12", "C:\\p", "C:\\p\\src\\a.cpp" },
        { "src/a.cpp:12", "C:\\p", "C:\\p\\src\\a.cpp" },
        { "src/a.cpp:12:3", "C:\\p", "C:\\p\\src\\a.cpp" },
        { "a.cpp:12", "C:\\p", "C:\\p\\a.cpp" },
        { "C:\\x\\a.cpp:7", nullptr, "C:\\x\\a.cpp" },
        { "my%20shot.png", "C:\\p", "C:\\p\\my shot.png" },
        { "../up.png", "C:\\p\\q", "C:\\p\\up.png" },
    };
    for (const auto& c : CASES) {
        CHECKF(target(c[0], c[1], out) == LINK_FILE, "%s", c[0]);
        CHECKF(!strcmp(out, c[2]), "%s -> %s", c[0], out);
    }
    CHECK(target("src/a.cpp", nullptr, out) == LINK_NONE);      // relative without a folder
    CHECK(target("src/a.cpp", "", out) == LINK_NONE);
}

TEST(test_link_target_image, "link target: image files") {
    CHECK(link_is_image("C:\\p\\a.png"));
    CHECK(link_is_image("C:\\p\\a.JPG"));
    CHECK(link_is_image("C:\\p\\a.jpeg"));
    CHECK(link_is_image("C:\\p\\a.gif"));
    CHECK(link_is_image("C:\\p\\a.webp"));
    CHECK(!link_is_image("C:\\p\\a.png.exe"));
    CHECK(!link_is_image("C:\\p.png\\readme"));
    CHECK(!link_is_image("C:\\p\\a.svg"));
    CHECK(!link_is_image(nullptr));
}
