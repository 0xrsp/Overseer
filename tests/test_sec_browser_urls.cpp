// What agents may open in the embedded browser (agent/delegate.h delegate_url_allowed, browser/url_input.h
// url_file_path): local files only inside the caller's folders, no browser-internal pages below full mode.
#include "agent/delegate.h"
#include "agent/perm.h"
#include "browser/url_input.h"
#include "test.h"
#include <string.h>

static bool file_path(const char* url, const char* want) {
    char out[512];
    if (!want) return !url_file_path(url, out, sizeof(out));
    return url_file_path(url, out, sizeof(out)) && !strcmp(out, want);
}

TEST(test_sec_browser_file_path, "browser: file: URLs map to the local path they open") {
    CHECK(file_path("file:///C:/work/site/index.html", "C:\\work\\site\\index.html"));
    CHECK(file_path("FILE:///c:/a%20b/c.html?x=1#top", "c:\\a b\\c.html"));
    CHECK(file_path("file://localhost/D:/x", "D:\\x"));
    CHECK(file_path("file:///C|/x", "C:\\x"));
    CHECK(file_path("file:///C:", "C:\\"));
    CHECK(file_path("file://server/share/a.html", "\\\\server\\share\\a.html"));
    CHECK(file_path("file:///C:/a/..%2F..%2Fb", "C:\\a\\..\\..\\b"));      // decoded: the caller resolves ".."
    CHECK(file_path("file:///C:/a%00b", nullptr));
    CHECK(file_path("file:///C:/a\tb", nullptr));
    CHECK(file_path("file:///etc/passwd", nullptr));
    CHECK(file_path("file:///", nullptr));
    CHECK(file_path("https://x/C:/a", nullptr));
    char small[8];
    CHECK(!url_file_path("file:///C:/abcdefgh", small, sizeof(small)));
}

TEST(test_sec_browser_url_allowed, "browser: agents open local files only inside their folders, no internal pages") {
    const char* const roots[] = { "C:\\src\\app", "\\\\nas\\share\\proj" };
    DelegateScope ask = {};
    ask.mode = PERM_ASK;
    ask.roots = roots;
    ask.root_count = 2;
    char why[256];
    // Web pages: always.
    const char* web[] = { "https://example.com/x", "http://localhost:5173/", "HTTP://a", "data:text/html,<b>x</b>", "about:blank",
                          "about:srcdoc", "blob:https://a/1-2", "wss://a/ws", "view-source:https://a/" };
    for (const char* u : web) CHECKF(delegate_url_allowed(&ask, u, why, sizeof(why)), "%s: %s", u, why);
    // Files inside the folders.
    CHECK(delegate_url_allowed(&ask, "file:///C:/src/app/web/index.html", why, sizeof(why)));
    CHECK(delegate_url_allowed(&ask, "file:///c:/SRC/App/", why, sizeof(why)));
    CHECK(delegate_url_allowed(&ask, "file://nas/share/proj/a.html", why, sizeof(why)));
    // Files elsewhere: no (incl. tricks that leave the folder, name prefixes, other hosts).
    const char* bad[] = { "file:///C:/Users/me/.ssh/id_rsa", "file:///C:/src/app/../../Users/me/x", "file:///C:/src/app/..%2F..%2FUsers",
                          "file:///C:/src/application/x", "file:///C:/", "file://evil.example/share/x", "file://C:/src/app/x",
                          "view-source:file:///C:/Users/me/x", "view-source:file:///C:/src/app/../secret",
                          "chrome://version", "devtools://devtools/bundled/inspector.html", "chrome-extension://x/y",
                          "about:version", "about:settings", "filesystem:file:///x", "javascript:alert(1)", "ms-settings:display",
                          "C:/src/app/x", "", "file:///C:/src/app/a%00b" };
    for (const char* u : bad) CHECKF(!delegate_url_allowed(&ask, u, why, sizeof(why)) && why[0], "%s", u);
    CHECK(delegate_url_allowed(&ask, "view-source:file:///C:/src/app/a.html", why, sizeof(why)));
    // No folders (unknown caller): no local files at all.
    DelegateScope none = {};
    none.mode = PERM_AUTO_EDIT;
    CHECK(!delegate_url_allowed(&none, "file:///C:/src/app/a.html", why, sizeof(why)));
    CHECK(delegate_url_allowed(&none, "https://a/", why, sizeof(why)));
    // Full mode: anything.
    DelegateScope full = {};
    full.mode = PERM_FULL;
    CHECK(delegate_url_allowed(&full, "file:///C:/Users/me/x", why, sizeof(why)) && !why[0]);
    CHECK(delegate_url_allowed(&full, "chrome://version", why, sizeof(why)));
}
