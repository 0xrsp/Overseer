#include "core/str.h"
#include "core/vec.h"
#include "test.h"
#include <string.h>

TEST(test_str_copy, "core: str_copy truncates on UTF-8 boundaries") {
    char buf[5];
    CHECK(str_copy(buf, sizeof(buf), "abc") == 3 && !strcmp(buf, "abc"));
    CHECK(str_copy(buf, sizeof(buf), "abcdef") == 4 && !strcmp(buf, "abcd"));
    // "ab€" = 61 62 E2 82 AC: 4 bytes of room would split the euro sign.
    CHECK(str_copy(buf, sizeof(buf), "ab\xE2\x82\xAC") == 2 && !strcmp(buf, "ab"));
    CHECK(str_append(buf, sizeof(buf), "xyz") == 4 && !strcmp(buf, "abxy"));
}

TEST(test_utf8_wide, "core: UTF-8 <-> UTF-16 round trip") {
    wchar_t w[16];
    char s[32];
    CHECK(wide_from_utf8(w, 16, "K:\\\xC3\xA9t\xC3\xA9") == 6);
    CHECK(utf8_from_wide(s, sizeof(s), w) == 8 && !strcmp(s, "K:\\\xC3\xA9t\xC3\xA9"));
    char e[4];
    CHECK(utf8_encode(0x1F600, e) == 4 && (u8)e[0] == 0xF0);
    CHECK(utf8_encode(0xD800, e) == 3);     // surrogate → U+FFFD
}

TEST(test_vec, "core: Vec push / append") {
    Vec<u32> v = {};
    for (u32 i = 0; i < 1000; ++i) CHECK(vec_push(&v, i));
    const u32 more[3] = { 7, 8, 9 };
    CHECK(vec_append(&v, more, 3));
    CHECK(v.count == 1003 && v.data[999] == 999 && v.data[1002] == 9);
    vec_free(&v);
    CHECK(v.data == nullptr && v.count == 0);
}
