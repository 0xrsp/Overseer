// Pure path / glob / wildcard / regex helpers (agent/glob.h).
#include "agent/glob.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

TEST(test_glob_match_table, "agent: glob matcher table") {
    struct Row { const char* pattern; const char* path; u32 flags; bool expect; };
    static const Row rows[] = {
        { "*.ts", "a.ts", 0, true },
        { "*.ts", "src/a.ts", 0, false },
        { "**/*.ts", "src/a.ts", 0, true },
        { "**/*.ts", "a.ts", 0, true },
        { "**/*.ts", "a/b/c/d.ts", 0, true },
        { "src/**", "src/a/b.c", 0, true },
        { "src/**/*.c", "src/x.c", 0, true },
        { "src/**/*.c", "src/a/b/x.c", 0, true },
        { "src/**/*.c", "lib/a/x.c", 0, false },
        { "src/*/x.c", "src/a/b/x.c", 0, false },
        { "src/*/x.c", "src/a/x.c", 0, true },
        { "*.{c,h}", "x.h", 0, true },
        { "*.{c,h}", "x.cpp", 0, false },
        { "{src,lib}/**/*.{js,ts}", "lib/a/b.ts", 0, true },
        { "{src,lib}/**/*.{js,ts}", "doc/a/b.ts", 0, false },
        { "{a,{b,c}}.txt", "c.txt", 0, true },
        { "a?c", "abc", 0, true },
        { "a?c", "ac", 0, false },
        { "[a-c]x", "bx", 0, true },
        { "[!a-c]x", "bx", 0, false },
        { "[^a-c]x", "dx", 0, true },
        { "[]]x", "]x", 0, true },
        { "[abc", "[abc", 0, true },
        { "*.TS", "a.ts", 0, true },
        { "*.TS", "a.ts", GLOB_CASE, false },
        { "README.md", "readme.MD", 0, true },
        { "**", "anything/at/all", 0, true },
        { "src\\**\\*.c", "src/a/x.c", 0, true },
        { "./src/*.c", "src/x.c", 0, true },
        { "*a*a*a*a*a*a*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaac", 0, false },
        { "**/**/**/**/x", "a/b/c/d/e/f/g/h/i/j/k/l/y", 0, false },
        { "\xC3\xBC*.txt", "\xC3\xBC" "ber.txt", 0, true },
        { "?ber.txt", "\xC3\xBC" "ber.txt", 0, true },
        { "*", "", 0, false },      // an empty path has no segment to match
        { "**", "", 0, true },
        { "x", "", 0, false },
    };
    for (const Row& r : rows)
        CHECKF(glob_match(r.pattern, r.path, r.flags) == r.expect, "glob_match(\"%s\", \"%s\") != %d", r.pattern, r.path, r.expect);
}

TEST(test_glob_prefix, "agent: glob literal prefix") {
    char buf[256];
    glob_literal_prefix("src/app/**/*.cpp", buf, sizeof(buf));
    CHECKF(!strcmp(buf, "src/app"), "got %s", buf);
    glob_literal_prefix("*.ts", buf, sizeof(buf));
    CHECK(!strcmp(buf, ""));
    glob_literal_prefix("./src/x/*.c", buf, sizeof(buf));
    CHECKF(!strcmp(buf, "src/x"), "got %s", buf);
    glob_literal_prefix("src/main.cpp", buf, sizeof(buf));
    CHECKF(!strcmp(buf, "src"), "got %s", buf);
    CHECK(glob_has_magic("a/*.c") && glob_has_magic("{a,b}") && !glob_has_magic("a/b.c"));
}

TEST(test_wild_match, "agent: flat wildcard") {
    CHECK(wild_match("git status*", "git status --short"));
    CHECK(wild_match("git status*", "git status"));
    CHECK(!wild_match("git status*", "git log"));
    CHECK(wild_match("npm run *", "npm run build"));
    CHECK(wild_match("*", ""));
    CHECK(wild_match("a?c", "abc"));
    CHECK(wild_match("cat */x", "cat src/a/x"));
    CHECK(!wild_match("Git*", "git"));
}

TEST(test_path_resolve, "agent: path normalization") {
    struct Row { const char* path; const char* expect; };   // expect null = invalid
    static const Row rows[] = {
        { "src/a.c", "C:\\proj\\src\\a.c" },
        { "src\\..\\b.c", "C:\\proj\\b.c" },
        { "./src//x/./y", "C:\\proj\\src\\x\\y" },
        { ".", "C:\\proj" },
        { "C:/x/y", "C:\\x\\y" },
        { "c:\\x\\", "C:\\x" },
        { "C:\\", "C:\\" },
        { "/c/Users/x", "C:\\Users\\x" },
        { "/d", "D:\\" },
        { "/src/a", "C:\\proj\\src\\a" },
        { "\\\\?\\C:\\x", "C:\\x" },
        { "//srv/share/x/../y", "\\\\srv\\share\\y" },
        { "\\\\?\\UNC\\srv\\share\\x", "\\\\srv\\share\\x" },
        { "..", "C:\\" },
        { "../..", nullptr },
        { "C:\\..", nullptr },
        { "C:", nullptr },
        { "C:x", nullptr },
        { "a*b", nullptr },
        { "a?b", nullptr },
        { "file.txt:stream", nullptr },
        { "\\\\.\\PhysicalDrive0", nullptr },
        { "", nullptr },
        { "a\nb", nullptr },
        { "//srv", nullptr },
    };
    for (const Row& r : rows) {
        char out[PATH_CAP];
        const bool ok = path_resolve("C:\\proj", r.path, out, sizeof(out));
        if (!r.expect) CHECKF(!ok, "path_resolve(\"%s\") should fail, got %s", r.path, out);
        else CHECKF(ok && !strcmp(out, r.expect), "path_resolve(\"%s\") = %s, want %s", r.path, ok ? out : "(fail)", r.expect);
    }
    char out[PATH_CAP];
    CHECK(!path_resolve(nullptr, "rel", out, sizeof(out)));
    CHECK(path_resolve(nullptr, "C:/abs", out, sizeof(out)));
    char* huge = (char*)malloc(PATH_CAP + 10);
    memset(huge, 'a', PATH_CAP + 9);
    huge[PATH_CAP + 9] = 0;
    CHECK(!path_resolve("C:\\proj", huge, out, sizeof(out)));
    free(huge);
}

TEST(test_path_inside, "agent: root containment") {
    CHECK(path_inside("C:\\proj\\a", "C:\\proj"));
    CHECK(path_inside("C:\\proj", "C:\\proj"));
    CHECK(!path_inside("C:\\proja", "C:\\proj"));
    CHECK(path_inside("c:\\PROJ\\x", "C:\\proj"));
    CHECK(path_inside("C:\\x", "C:\\"));
    CHECK(!path_inside("D:\\x", "C:\\"));
    char rel[256];
    CHECK(path_relative("C:\\proj", "C:\\proj\\src\\a.c", rel, sizeof(rel)) && !strcmp(rel, "src/a.c"));
    CHECK(path_relative("C:\\proj", "C:\\proj", rel, sizeof(rel)) && !strcmp(rel, "."));
    CHECK(!path_relative("C:\\proj", "C:\\other\\a", rel, sizeof(rel)));
}

TEST(test_regex_table, "agent: regex subset") {
    struct Row { const char* pattern; const char* text; bool icase; bool expect; };
    static const Row rows[] = {
        { "foo", "a foo b", false, true },
        { "^foo", "a foo", false, false },
        { "^foo", "foo a", false, true },
        { "foo$", "a foo", false, true },
        { "foo$", "foo a", false, false },
        { "f.o", "fxo", false, true },
        { "\\d+", "abc123", false, true },
        { "\\d+", "abc", false, false },
        { "\\D", "123", false, false },
        { "colou?r", "color", false, true },
        { "(foo|bar)baz", "barbaz", false, true },
        { "(foo|bar)baz", "quxbaz", false, false },
        { "(?:ab)+c", "xababc", false, true },
        { "a{2,3}", "caab", false, true },
        { "a{3}", "caab", false, false },
        { "a{2,}b", "aaaab", false, true },
        { "x{1}y", "x{1}y", false, false },
        { "[a-z]+_[0-9]", "x_1", false, true },
        { "\\bint\\b", "print", false, false },
        { "\\bint\\b", "an int x", false, true },
        { "\\Bnt", "print", false, true },
        { "FOO", "foo", true, true },
        { "FOO", "foo", false, false },
        { "[A-Z]", "q", true, true },
        { "[^\\s]+", "   ", false, false },
        { "\\s", "a b", false, true },
        { "x*", "", false, true },
        { "(a*)*b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaac", false, false },
        { "(a|aa)*c", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab", false, false },
        { "foo\\(", "call foo(1)", false, true },
        { "a\\.c", "abc", false, false },
        { "a.c", "a\nc", false, false },
        { "\xC3\xBC" "ber", "F\xC3\xBC\xC3\x9F" "e \xC3\xBC" "ber", false, true },
        { "\xC3\xBC.e", "\xC3\xBCxe", false, true },
        { "a|", "zzz", false, true },
        { "TODO|FIXME", "// FIXME later", false, true },
        { "x+?y", "xxy", false, true },
    };
    Regex* re = (Regex*)malloc(sizeof(Regex));
    for (const Row& r : rows) {
        char err[128];
        const bool ok = re_compile(re, r.pattern, r.icase, err, sizeof(err));
        CHECKF(ok, "re_compile(\"%s\") failed: %s", r.pattern, err);
        if (ok) CHECKF(re_search(re, r.text, (u32)strlen(r.text)) == r.expect, "re_search(\"%s\", \"%s\") != %d", r.pattern, r.text, r.expect);
    }
    static const char* const bad[] = { "(abc", "abc)", "*a", "[abc", "a{1000}", "\\1", "(?=x)", "a\\" };
    for (const char* b : bad) {
        char err[128] = "";
        CHECKF(!re_compile(re, b, false, err, sizeof(err)) && err[0], "re_compile(\"%s\") should fail", b);
    }
    // Deep nesting / huge patterns degrade into an error, never a crash.
    char deep[400];
    for (u32 i = 0; i < 100; ++i) deep[i] = '(';
    deep[100] = 'a';
    for (u32 i = 0; i < 100; ++i) deep[101 + i] = ')';
    deep[201] = 0;
    char err[128];
    CHECK(!re_compile(re, deep, false, err, sizeof(err)));
    CHECK(!re_compile(re, "(((((a{100}){100}){100})))", false, err, sizeof(err)));
    free(re);
}
