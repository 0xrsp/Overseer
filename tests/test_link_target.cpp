// Markdown link destinations in model output (text/link_target.h).
#include "test.h"
#include "core/str.h"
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
