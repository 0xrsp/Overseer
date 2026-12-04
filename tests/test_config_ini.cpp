// Generic ini reader / writer (config/ini.h).
#include "config/ini.h"
#include "core/json.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

static bool parse(IniDoc* d, const char* text) { return ini_parse(d, text, strlen(text)); }

TEST(test_ini_basic, "config: ini sections, keys, comments, BOM, CRLF") {
    IniDoc d = {};
    const char* text = "\xEF\xBB\xBF; comment\r\n"
                       "top=level\r\n"
                       "[General]\r\n"
                       "  Name = Value with spaces  \r\n"
                       "# another comment\n"
                       "Cmd=cmd /c echo a;b # not a comment\n"
                       "Empty=\n"
                       "no equals sign here\n"
                       "=no key\n"
                       "[ Other ]\n"
                       "x=1\n";
    CHECK(parse(&d, text));
    CHECK(d.sections.count == 3);
    CHECK(!strcmp(ini_get(&d, ini_section(&d, ""), "top"), "level"));
    const u32 g = ini_section(&d, "general");     // case-insensitive
    CHECK(g != INI_NONE);
    CHECK(!strcmp(ini_get(&d, g, "NAME"), "Value with spaces"));
    CHECK(!strcmp(ini_get(&d, g, "Cmd"), "cmd /c echo a;b # not a comment"));
    CHECK(ini_has(&d, g, "Empty") && !strcmp(ini_get(&d, g, "Empty", "def"), ""));
    CHECK(!strcmp(ini_get(&d, g, "missing", "def"), "def"));
    CHECK(ini_get_i64(&d, ini_section(&d, "Other"), "x", 0, 0, 10) == 1);
    CHECK(ini_section(&d, "Nope") == INI_NONE);
    CHECK(!strcmp(ini_get(&d, INI_NONE, "x", "d"), "d"));
    ini_free(&d);
}

TEST(test_ini_duplicates, "config: ini duplicate keys and repeated sections") {
    IniDoc d = {};
    CHECK(parse(&d, "[A]\nk=1\nk=2\nList=a\nList=b\nList=c\n[S]\nn=x\n[S]\nn=y\n[A]\nk=3\n"));
    const u32 a = ini_section(&d, "A");
    CHECK(!strcmp(ini_get(&d, a, "k"), "2"));            // last one wins inside a section
    u32 count = 0;
    char all[16] = {};
    for (u32 e = ini_next(&d, a, "list"); e != INI_NONE; e = ini_next(&d, a, "list", e)) all[count++] = ini_value(&d, e)[0];
    CHECK(count == 3 && !strcmp(all, "abc"));
    const u32 s1 = ini_section(&d, "S"), s2 = ini_section(&d, "S", s1);
    CHECK(s1 != INI_NONE && s2 != INI_NONE && ini_section(&d, "S", s2) == INI_NONE);
    CHECK(!strcmp(ini_get(&d, s1, "n"), "x") && !strcmp(ini_get(&d, s2, "n"), "y"));
    CHECK(!strcmp(ini_get(&d, ini_section(&d, "A", a), "k"), "3"));
    ini_free(&d);
}

TEST(test_ini_malformed, "config: ini malformed headers and values") {
    IniDoc d = {};
    CHECK(parse(&d, "[Good]\nk=1\n[Broken\nk=2\n[]\nk=3\n\"=\n[Good]x\nb=maybe\nn=12x\nf=nan\nbig=99999999999999999999\n"));
    CHECK(!strcmp(ini_get(&d, ini_section(&d, "Good"), "k"), "1"));      // the broken header's key didn't leak
    const u32 g2 = ini_section(&d, "Good", ini_section(&d, "Good"));
    CHECK(g2 != INI_NONE);
    CHECK(ini_get_bool(&d, g2, "b", true) == true);
    CHECK(ini_get_i64(&d, g2, "n", 7, 0, 100) == 7);
    CHECK(ini_get_f32(&d, g2, "f", 2.0f, 0, 10) == 2.0f);
    CHECK(ini_get_u64(&d, g2, "big", 5) == 5);
    i64 v;
    CHECK(ini_parse_i64("-42", &v) && v == -42);
    CHECK(!ini_parse_i64("--1", &v) && !ini_parse_i64("", &v) && !ini_parse_i64("1 ", &v));
    CHECK(ini_get_i64(&d, ini_section(&d, "Good"), "k", 0, 5, 10) == 5);   // clamped
    ini_free(&d);
    CHECK(ini_parse(&d, nullptr, 0) && d.sections.count == 0);
    ini_free(&d);
}

TEST(test_ini_roundtrip, "config: ini writer round trips odd values") {
    const char* values[] = {
        "plain", "", "  leading and trailing  ", "\"starts with a quote", "ends with a quote\"", "C:\\path\\to\\file.txt",
        "multi\nline\r\nvalue", "tab\there", "ctl\x01\x1f", "back\\slash \"quoted\"", "a=b=c", "; not a comment",
        "\xC3\xA9t\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80", "\\x41 stays", "[not a section]",
    };
    Vec<char> out = {};
    ini_put_comment(&out, "header\ncomment");
    ini_put_section(&out, "S");
    for (u32 i = 0; i < ARRAY_COUNT(values); ++i) ini_put(&out, "K", values[i]);
    ini_put_u64(&out, "U", 18446744073709551615ull);
    ini_put_i64(&out, "I", -9223372036854775807ll);
    ini_put_bool(&out, "B", true);
    ini_put_f32(&out, "F", 13.37f);
    IniDoc d = {};
    CHECK(ini_parse(&d, out.data, out.count));
    const u32 s = ini_section(&d, "S");
    u32 i = 0;
    for (u32 e = ini_next(&d, s, "K"); e != INI_NONE; e = ini_next(&d, s, "K", e), ++i)
        CHECKF(i < ARRAY_COUNT(values) && !strcmp(ini_value(&d, e), values[i]), "value %u: [%s]", i, ini_value(&d, e));
    CHECK(i == ARRAY_COUNT(values));
    CHECK(ini_get_u64(&d, s, "U", 0) == 18446744073709551615ull);
    CHECK(ini_get_i64(&d, s, "I", 0, INT64_MIN, INT64_MAX) == -9223372036854775807ll);
    CHECK(ini_get_bool(&d, s, "B", false));
    CHECK(ini_get_f32(&d, s, "F", 0, 0, 100) == 13.37f);
    // Plain paths are written unquoted.
    CHECK(strstr(out.data, "K=C:\\path\\to\\file.txt\r\n") != nullptr);
    ini_free(&d);
    vec_free(&out);
}

TEST(test_ini_long_lines, "config: ini very long lines") {
    const u32 ok_len = 200 * 1024, bad_len = INI_LINE_MAX + 10;
    Vec<char> text = {};
    buf_append(&text, "[S]\nbefore=1\nlong=", 18);
    for (u32 i = 0; i < ok_len; ++i) buf_append(&text, "x", 1);
    buf_append(&text, "\ntoo_long=", 10);
    for (u32 i = 0; i < bad_len; ++i) buf_append(&text, "y", 1);
    buf_append(&text, "\nafter=2", 8);       // no final newline
    IniDoc d = {};
    CHECK(ini_parse(&d, text.data, text.count));
    const u32 s = ini_section(&d, "S");
    CHECK(strlen(ini_get(&d, s, "long")) == ok_len);
    CHECK(!ini_has(&d, s, "too_long"));
    CHECK(!strcmp(ini_get(&d, s, "before"), "1") && !strcmp(ini_get(&d, s, "after"), "2"));
    char small[8] = "keep";
    ini_get_str(&d, s, "long", small, sizeof(small));
    CHECK(!strcmp(small, "xxxxxxx"));
    ini_get_str(&d, s, "missing", small, sizeof(small));
    CHECK(!strcmp(small, "xxxxxxx"));
    ini_free(&d);
    vec_free(&text);
}

TEST(test_ini_garbage, "config: ini survives random bytes") {
    u32 seed = 12345;
    char buf[4096];
    for (u32 round = 0; round < 200; ++round) {
        for (u32 i = 0; i < sizeof(buf); ++i) {
            seed = seed * 1103515245u + 12345u;
            const char alphabet[] = "[]=\";#\\\r\nabcK x\x01\xC3\xFF";
            buf[i] = alphabet[(seed >> 16) % (sizeof(alphabet) - 1)];
        }
        IniDoc d = {};
        CHECK(ini_parse(&d, buf, sizeof(buf)));
        for (u32 e = 0; e < d.entries.count; ++e) CHECK(ini_key(&d, e)[0] != 0);
        ini_free(&d);
    }
}
