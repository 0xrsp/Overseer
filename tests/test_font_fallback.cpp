#include "test.h"
#include "text/font_fallback.h"
#include <string.h>

TEST(test_fallback_class, "text: font fallback classes") {
    CHECK(fallback_class('A') == FB_NONE);
    CHECK(fallback_class(0x0E01) == FB_NONE);       // Thai
    CHECK(fallback_class(0x2192) == FB_SYMBOL);     // →
    CHECK(fallback_class(0x2713) == FB_SYMBOL);     // ✓
    CHECK(fallback_class(0x2714) == FB_SYMBOL);     // ✔ (text default: stays a tinted symbol)
    CHECK(fallback_class(0x2699) == FB_SYMBOL);     // ⚙
    CHECK(fallback_class(0x25BE) == FB_SYMBOL);     // ▾
    CHECK(fallback_class(0x2764) == FB_EMOJI);      // ❤ (text default, nearly always ❤️)
    CHECK(fallback_class(0x1F96D) == FB_EMOJI);     // 🥭
    CHECK(fallback_class(0x1F600) == FB_EMOJI);     // 😀
    CHECK(fallback_class(0x1F44D) == FB_EMOJI);     // 👍
    CHECK(fallback_class(0x1F3FD) == FB_EMOJI);     // skin tone modifier
    CHECK(fallback_class(0x1F1EF) == FB_EMOJI);     // regional indicator J
    CHECK(fallback_class(0x1F680) == FB_EMOJI);     // 🚀
    CHECK(fallback_class(0x1F6E0) == FB_EMOJI);     // 🛠 (text default in the pictographic blocks)
    CHECK(fallback_class(0x2705) == FB_EMOJI);      // ✅
    CHECK(fallback_class(0x1F650) == FB_NONE);      // ornamental dingbat
    CHECK(fallback_class(0xFE0F) == FB_IGNORE);
    CHECK(fallback_class(0x200D) == FB_IGNORE);
    CHECK(fallback_class(0xE0067) == FB_IGNORE);    // tag letter
    CHECK(fallback_class(0x65E5) == FB_HAN);        // 日
    CHECK(fallback_class(0x3002) == FB_HAN);        // 。
    CHECK(fallback_class(0x3042) == FB_JA);         // あ
    CHECK(fallback_class(0x30AB) == FB_JA);         // カ
    CHECK(fallback_class(0xFF76) == FB_JA);         // halfwidth ｶ
    CHECK(fallback_class(0xD55C) == FB_KO);         // 한
    CHECK(fallback_class(0x3105) == FB_TC);         // ㄅ
    CHECK(fallback_class(0x20BB7) == FB_HAN);       // 𠮷
    CHECK(fallback_class(0x1F22F) == FB_EMOJI);     // 🈯 (emoji wins over the enclosed ideographs)
    CHECK(fallback_class(0x1F210) == FB_HAN);       // 🈐
}

TEST(test_fallback_main_exclude, "text: font fallback main font excludes") {
    // Every excluded range is sorted, ≤ 32 pairs (ImGui's limit), and covers the text-default emoji Inter has.
    const u32* r = fallback_main_exclude_ranges();
    u32 n = 0;
    bool heart = false, sun = false, arrow = false;
    for (; r[n]; n += 2) {
        CHECK(r[n + 1] >= r[n]);
        if (n) CHECK(r[n] > r[n - 1]);
        heart |= 0x2764 >= r[n] && 0x2764 <= r[n + 1];
        sun |= 0x2600 >= r[n] && 0x2600 <= r[n + 1];
        arrow |= 0x2192 >= r[n] && 0x2192 <= r[n + 1];
    }
    CHECK(n <= 64 && heart && sun && !arrow);
}

TEST(test_fallback_han_pref, "text: font fallback Han preference") {
    const char* en[] = { "en-US" };
    CHECK(fallback_han_pref(en, 1) == FB_SC);
    CHECK(fallback_han_pref(nullptr, 0) == FB_SC);
    const char* ja[] = { "en-US", "ja-JP" };
    CHECK(fallback_han_pref(ja, 2) == FB_JA);
    const char* ko[] = { "ko", "ja" };
    CHECK(fallback_han_pref(ko, 2) == FB_KO);
    const char* tw[] = { "zh-TW" };
    CHECK(fallback_han_pref(tw, 1) == FB_TC);
    const char* hant[] = { "zh-Hant-HK" };
    CHECK(fallback_han_pref(hant, 1) == FB_TC);
    const char* cn[] = { "ZH-cn" };
    CHECK(fallback_han_pref(cn, 1) == FB_SC);
    const char* jav[] = { "jv-ID", "kok" };     // Javanese / Konkani: not ja / ko
    CHECK(fallback_han_pref(jav, 2) == FB_SC);
}

TEST(test_fallback_families, "text: font fallback families") {
    u32 n = 0;
    const char* const* f = fallback_families(FB_EMOJI, &n);
    CHECK(n >= 2 && !strcmp(f[0], "Noto Color Emoji"));
    bool segoe = false;
    for (u32 i = 0; i < n; ++i) segoe |= !strcmp(f[i], "Segoe UI Emoji");
    CHECK(segoe);
    f = fallback_families(FB_JA, &n);
    CHECK(n >= 3 && !strncmp(f[0], "Noto", 4));
    CHECK(fallback_families(FB_NONE, &n) == nullptr && n == 0);
    CHECK(fallback_families(FB_HAN, &n) == nullptr && n == 0);
    CHECK(!strcmp(fallback_locale(FB_KO), "ko-kr"));
    CHECK(fallback_locale(FB_EMOJI) == nullptr);
}

// Minimal TTF: table directory with head + hhea.
static u32 make_ttf(u8* buf, u32 upem, i16 asc, i16 desc) {
    memset(buf, 0, 256);
    buf[0] = 0; buf[1] = 1; buf[2] = 0; buf[3] = 0;
    buf[5] = 2;                             // numTables
    auto rec = [&](u32 at, const char* tag, u32 off, u32 len) {
        memcpy(buf + at, tag, 4);
        buf[at + 8] = (u8)(off >> 24); buf[at + 9] = (u8)(off >> 16); buf[at + 10] = (u8)(off >> 8); buf[at + 11] = (u8)off;
        buf[at + 12] = (u8)(len >> 24); buf[at + 13] = (u8)(len >> 16); buf[at + 14] = (u8)(len >> 8); buf[at + 15] = (u8)len;
    };
    rec(12, "head", 64, 54);
    rec(28, "hhea", 128, 36);
    buf[64 + 18] = (u8)(upem >> 8); buf[64 + 19] = (u8)upem;
    buf[128 + 4] = (u8)((u16)asc >> 8); buf[128 + 5] = (u8)asc;
    buf[128 + 6] = (u8)((u16)desc >> 8); buf[128 + 7] = (u8)desc;
    return 164;
}

TEST(test_ttf_em_per_height, "text: TTF em per height") {
    u8 buf[256];
    const u32 n = make_ttf(buf, 2048, 1984, -494);  // Inter-like
    const f32 r = ttf_em_per_height(buf, n, 0);
    CHECKF(r > 0.8264f && r < 0.8266f, "got %f", (double)r);
    CHECK(ttf_em_per_height(buf, n, 1) == 0.0f);
    CHECK(ttf_em_per_height(buf, 100, 0) == 0.0f);      // hhea cut off
    CHECK(ttf_em_per_height(buf, 8, 0) == 0.0f);
    CHECK(ttf_em_per_height(nullptr, 0, 0) == 0.0f);
    make_ttf(buf, 1000, 0, 0);
    CHECK(ttf_em_per_height(buf, n, 0) == 0.0f);        // zero height
    make_ttf(buf, 2048, 1984, -494);
    buf[5] = 0xFF;                                      // numTables past the end
    CHECK(ttf_em_per_height(buf, n, 0) == 0.0f);
}
