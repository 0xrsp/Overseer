// Fallback font choice: code point classes (range tables), family lists, the TTF em-size helper.
#include "text/font_fallback.h"

namespace {
struct CpRange {
    u32 first, last;
};
struct ClassRange {
    u32 first, last;
    FallbackClass cls;
};
}  // namespace

static bool in_ranges(const CpRange* t, u32 n, u32 cp) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (cp < t[mid].first) hi = mid;
        else if (cp > t[mid].last) lo = mid + 1;
        else return true;
    }
    return false;
}

// Emoji_Presentation=Yes (Unicode 15.1 emoji-data.txt), merged ranges.
static const CpRange EMOJI_PRESENTATION[] = {
    { 0x231A, 0x231B }, { 0x23E9, 0x23EC }, { 0x23F0, 0x23F0 }, { 0x23F3, 0x23F3 }, { 0x25FD, 0x25FE }, { 0x2614, 0x2615 },
    { 0x2648, 0x2653 }, { 0x267F, 0x267F }, { 0x2693, 0x2693 }, { 0x26A1, 0x26A1 }, { 0x26AA, 0x26AB }, { 0x26BD, 0x26BE },
    { 0x26C4, 0x26C5 }, { 0x26CE, 0x26CE }, { 0x26D4, 0x26D4 }, { 0x26EA, 0x26EA }, { 0x26F2, 0x26F3 }, { 0x26F5, 0x26F5 },
    { 0x26FA, 0x26FA }, { 0x26FD, 0x26FD }, { 0x2705, 0x2705 }, { 0x270A, 0x270B }, { 0x2728, 0x2728 }, { 0x274C, 0x274C },
    { 0x274E, 0x274E }, { 0x2753, 0x2755 }, { 0x2757, 0x2757 }, { 0x2795, 0x2797 }, { 0x27B0, 0x27B0 }, { 0x27BF, 0x27BF },
    { 0x2B1B, 0x2B1C }, { 0x2B50, 0x2B50 }, { 0x2B55, 0x2B55 }, { 0x1F004, 0x1F004 }, { 0x1F0CF, 0x1F0CF }, { 0x1F18E, 0x1F18E },
    { 0x1F191, 0x1F19A }, { 0x1F1E6, 0x1F1FF }, { 0x1F201, 0x1F201 }, { 0x1F21A, 0x1F21A }, { 0x1F22F, 0x1F22F }, { 0x1F232, 0x1F236 },
    { 0x1F238, 0x1F23A }, { 0x1F250, 0x1F251 }, { 0x1F300, 0x1F320 }, { 0x1F32D, 0x1F335 }, { 0x1F337, 0x1F37C }, { 0x1F37E, 0x1F393 },
    { 0x1F3A0, 0x1F3CA }, { 0x1F3CF, 0x1F3D3 }, { 0x1F3E0, 0x1F3F0 }, { 0x1F3F4, 0x1F3F4 }, { 0x1F3F8, 0x1F43E }, { 0x1F440, 0x1F440 },
    { 0x1F442, 0x1F4FC }, { 0x1F4FF, 0x1F53D }, { 0x1F54B, 0x1F54E }, { 0x1F550, 0x1F567 }, { 0x1F57A, 0x1F57A }, { 0x1F595, 0x1F596 },
    { 0x1F5A4, 0x1F5A4 }, { 0x1F5FB, 0x1F64F }, { 0x1F680, 0x1F6C5 }, { 0x1F6CC, 0x1F6CC }, { 0x1F6D0, 0x1F6D2 }, { 0x1F6D5, 0x1F6D7 },
    { 0x1F6DC, 0x1F6DF }, { 0x1F6EB, 0x1F6EC }, { 0x1F6F4, 0x1F6FC }, { 0x1F7E0, 0x1F7EB }, { 0x1F7F0, 0x1F7F0 }, { 0x1F90C, 0x1F93A },
    { 0x1F93C, 0x1F945 }, { 0x1F947, 0x1F9FF }, { 0x1FA70, 0x1FA7C }, { 0x1FA80, 0x1FA88 }, { 0x1FA90, 0x1FABD }, { 0x1FABF, 0x1FAC5 },
    { 0x1FACE, 0x1FADB }, { 0x1FAE0, 0x1FAE8 }, { 0x1FAF0, 0x1FAF8 },
};

// Text-default emoji that are nearly always meant as color emoji (written with U+FE0F, which per-code-point
// rendering can't see): hearts, weather, hands, hazard / tool signs, travel. Not arrows, checks, crosses, suits,
// geometric shapes or ⚙: those read as UI symbols and stay tinted text.
static const CpRange EMOJI_TEXT_DEFAULT[] = {
    { 0x23F1, 0x23F2 }, { 0x2600, 0x2604 }, { 0x260E, 0x260E }, { 0x2618, 0x2618 }, { 0x261D, 0x261D }, { 0x2620, 0x2620 },
    { 0x2622, 0x2623 }, { 0x262E, 0x262F }, { 0x2639, 0x263A }, { 0x2668, 0x2668 }, { 0x267B, 0x267B }, { 0x2692, 0x2692 },
    { 0x2694, 0x2697 }, { 0x269B, 0x269C }, { 0x26A0, 0x26A0 }, { 0x26B0, 0x26B1 }, { 0x26C8, 0x26C8 }, { 0x26CF, 0x26CF },
    { 0x26D1, 0x26D1 }, { 0x26D3, 0x26D3 }, { 0x26E9, 0x26E9 }, { 0x26F0, 0x26F1 }, { 0x26F4, 0x26F4 }, { 0x26F7, 0x26F9 },
    { 0x2708, 0x2709 }, { 0x270C, 0x270D }, { 0x270F, 0x270F }, { 0x2712, 0x2712 }, { 0x2733, 0x2734 }, { 0x2744, 0x2744 },
    { 0x2747, 0x2747 }, { 0x2763, 0x2764 },
};

// Pictographic blocks of plane 1 whose text-default members (🖥 🛠 🗂 🌡 ...) are emoji in practice.
static const CpRange EMOJI_BLOCKS[] = {
    { 0x1F300, 0x1F64F }, { 0x1F680, 0x1F6FF }, { 0x1F900, 0x1F9FF }, { 0x1FA70, 0x1FAFF },
};

// Symbol blocks with emoji forms (arrows, technical, geometric shapes, misc symbols, dingbats, ...): left to the
// system fallback, their text-style members would get Segoe UI Emoji's color glyphs.
static const CpRange SYMBOL_BLOCKS[] = {
    { 0x00A9, 0x00A9 }, { 0x00AE, 0x00AE }, { 0x203C, 0x203C }, { 0x2049, 0x2049 }, { 0x2122, 0x2122 }, { 0x2139, 0x2139 },
    { 0x2190, 0x21FF }, { 0x2300, 0x23FF }, { 0x24C2, 0x24C2 }, { 0x25A0, 0x27BF }, { 0x2900, 0x297F }, { 0x2B00, 0x2BFF },
    { 0x3030, 0x3030 }, { 0x303D, 0x303D }, { 0x3297, 0x3297 }, { 0x3299, 0x3299 },
};

// Default_Ignorable_Code_Point (the parts that occur in text): drawn as nothing instead of a missing-glyph box.
static const CpRange IGNORABLE[] = {
    { 0x034F, 0x034F }, { 0x061C, 0x061C }, { 0x115F, 0x1160 }, { 0x17B4, 0x17B5 }, { 0x180B, 0x180F }, { 0x200B, 0x200F },
    { 0x202A, 0x202E }, { 0x2060, 0x206F }, { 0x3164, 0x3164 }, { 0xFE00, 0xFE0F }, { 0xFEFF, 0xFEFF }, { 0xFFA0, 0xFFA0 },
    { 0x1BCA0, 0x1BCA3 }, { 0x1D173, 0x1D17A }, { 0xE0000, 0xE0FFF },
};

// CJK scripts, sorted.
static const ClassRange CJK[] = {
    { 0x1100, 0x11FF, FB_KO },      // Hangul Jamo
    { 0x2E80, 0x2FDF, FB_HAN },     // CJK / Kangxi radicals
    { 0x2FF0, 0x303F, FB_HAN },     // ideographic description, CJK symbols and punctuation
    { 0x3040, 0x30FF, FB_JA },      // Hiragana, Katakana
    { 0x3100, 0x312F, FB_TC },      // Bopomofo
    { 0x3130, 0x318F, FB_KO },      // Hangul compatibility Jamo
    { 0x3190, 0x319F, FB_HAN },     // Kanbun
    { 0x31A0, 0x31BF, FB_TC },      // Bopomofo extended
    { 0x31C0, 0x31EF, FB_HAN },     // CJK strokes
    { 0x31F0, 0x31FF, FB_JA },      // Katakana phonetic extensions
    { 0x3200, 0x9FFF, FB_HAN },     // enclosed CJK, compatibility, Ext A, Yijing, unified ideographs
    { 0xA960, 0xA97F, FB_KO },      // Hangul Jamo extended A
    { 0xAC00, 0xD7FF, FB_KO },      // Hangul syllables, Jamo extended B
    { 0xF900, 0xFAFF, FB_HAN },     // CJK compatibility ideographs
    { 0xFE30, 0xFE4F, FB_HAN },     // CJK compatibility forms
    { 0xFF00, 0xFF60, FB_HAN },     // fullwidth forms
    { 0xFF61, 0xFF9F, FB_JA },      // halfwidth Katakana
    { 0xFFA1, 0xFFDC, FB_KO },      // halfwidth Hangul
    { 0xFFE0, 0xFFE6, FB_HAN },     // fullwidth signs
    { 0x1AFF0, 0x1B16F, FB_JA },    // Kana extended / supplement
    { 0x1F200, 0x1F2FF, FB_HAN },   // enclosed ideographic supplement (emoji ones are caught first)
    { 0x20000, 0x3FFFF, FB_HAN },   // ideographs Ext B and later
};

FallbackClass fallback_class(u32 cp) {
    if (in_ranges(IGNORABLE, ARRAY_COUNT(IGNORABLE), cp)) return FB_IGNORE;
    if (in_ranges(EMOJI_PRESENTATION, ARRAY_COUNT(EMOJI_PRESENTATION), cp) ||
        in_ranges(EMOJI_TEXT_DEFAULT, ARRAY_COUNT(EMOJI_TEXT_DEFAULT), cp) || in_ranges(EMOJI_BLOCKS, ARRAY_COUNT(EMOJI_BLOCKS), cp))
        return FB_EMOJI;
    if (in_ranges(SYMBOL_BLOCKS, ARRAY_COUNT(SYMBOL_BLOCKS), cp)) return FB_SYMBOL;
    u32 lo = 0, hi = ARRAY_COUNT(CJK);
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (cp < CJK[mid].first) hi = mid;
        else if (cp > CJK[mid].last) lo = mid + 1;
        else return CJK[mid].cls;
    }
    return FB_NONE;
}

static const u32 MAIN_EXCLUDE[] = {
    0x231A, 0x231B, 0x23E9, 0x23F3, 0x25FD, 0x25FE, 0x2600, 0x27BF, 0x2B1B, 0x2B1C, 0x2B50, 0x2B50, 0x2B55, 0x2B55,
    0x1F000, 0x1FAFF, 0,
};

const u32* fallback_main_exclude_ranges() { return MAIN_EXCLUDE; }

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

// `tag` is `lang` or starts with `lang-` (case-insensitive).
static bool tag_is(const char* tag, const char* lang) {
    for (; *lang; ++tag, ++lang)
        if (lower(*tag) != *lang) return false;
    return *tag == 0 || *tag == '-' || *tag == '_';
}

static bool tag_has(const char* tag, const char* sub) {      // case-insensitive "-sub" part (zh-Hant-TW, zh-TW)
    for (const char* p = tag; *p; ++p) {
        if (*p != '-' && *p != '_') continue;
        if (tag_is(p + 1, sub)) return true;
    }
    return false;
}

FallbackClass fallback_han_pref(const char* const* tags, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        const char* t = tags[i];
        if (!t) continue;
        if (tag_is(t, "ja")) return FB_JA;
        if (tag_is(t, "ko")) return FB_KO;
        if (tag_is(t, "zh") || tag_is(t, "yue")) {
            if (tag_has(t, "hant") || tag_has(t, "tw") || tag_has(t, "hk") || tag_has(t, "mo")) return FB_TC;
            if (tag_has(t, "hans")) return FB_SC;
            return tag_is(t, "yue") ? FB_TC : FB_SC;
        }
    }
    return FB_SC;
}

static const char* const FAM_EMOJI[] = { "Noto Color Emoji", "Segoe UI Emoji", "Segoe UI Symbol" };
static const char* const FAM_SYMBOL[] = { "Noto Sans Symbols 2", "Noto Sans Symbols", "Segoe UI Symbol", "Noto Sans Math", "Cambria Math" };
static const char* const FAM_JA[] = { "Noto Sans JP", "Noto Sans CJK JP", "Yu Gothic UI", "Meiryo UI", "Meiryo", "MS Gothic" };
static const char* const FAM_KO[] = { "Noto Sans KR", "Noto Sans CJK KR", "Malgun Gothic", "Gulim" };
static const char* const FAM_SC[] = { "Noto Sans SC", "Noto Sans CJK SC", "Microsoft YaHei UI", "Microsoft YaHei", "SimSun" };
static const char* const FAM_TC[] = { "Noto Sans TC", "Noto Sans CJK TC", "Microsoft JhengHei UI", "Microsoft JhengHei", "MingLiU" };

const char* const* fallback_families(FallbackClass c, u32* count) {
    switch (c) {
    case FB_EMOJI: *count = ARRAY_COUNT(FAM_EMOJI); return FAM_EMOJI;
    case FB_SYMBOL: *count = ARRAY_COUNT(FAM_SYMBOL); return FAM_SYMBOL;
    case FB_JA: *count = ARRAY_COUNT(FAM_JA); return FAM_JA;
    case FB_KO: *count = ARRAY_COUNT(FAM_KO); return FAM_KO;
    case FB_SC: *count = ARRAY_COUNT(FAM_SC); return FAM_SC;
    case FB_TC: *count = ARRAY_COUNT(FAM_TC); return FAM_TC;
    default: *count = 0; return nullptr;
    }
}

const char* fallback_locale(FallbackClass c) {
    switch (c) {
    case FB_JA: return "ja-jp";
    case FB_KO: return "ko-kr";
    case FB_SC: return "zh-cn";
    case FB_TC: return "zh-tw";
    default: return nullptr;
    }
}

// ---- TTF tables -------------------------------------------------------------------------------------------

static u32 be16(const u8* p) { return (u32)p[0] << 8 | p[1]; }
static u32 be32(const u8* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }

// Offset of table `tag` in the font whose table directory is at `dir`; 0 when missing or out of bounds.
static u32 find_table(const u8* d, u32 size, u32 dir, const char* tag, u32 min_len) {
    if (dir > size || size - dir < 12) return 0;
    const u32 n = be16(d + dir + 4);
    if ((u64)n * 16 > size - dir - 12) return 0;
    for (u32 i = 0; i < n; ++i) {
        const u8* rec = d + dir + 12 + i * 16;
        if (rec[0] != (u8)tag[0] || rec[1] != (u8)tag[1] || rec[2] != (u8)tag[2] || rec[3] != (u8)tag[3]) continue;
        const u32 off = be32(rec + 8), len = be32(rec + 12);
        if (len < min_len || off > size || size - off < min_len) return 0;
        return off;
    }
    return 0;
}

f32 ttf_em_per_height(const void* data, u32 size, u32 font_no) {
    const u8* d = (const u8*)data;
    if (!d || size < 12) return 0.0f;
    u32 dir = 0;
    if (d[0] == 't' && d[1] == 't' && d[2] == 'c' && d[3] == 'f') {
        const u32 fonts = be32(d + 8);
        if (font_no >= fonts || 12 + (u64)font_no * 4 + 4 > size) return 0.0f;
        dir = be32(d + 12 + font_no * 4);
    } else if (font_no != 0) {
        return 0.0f;
    }
    const u32 head = find_table(d, size, dir, "head", 54), hhea = find_table(d, size, dir, "hhea", 36);
    if (!head || !hhea) return 0.0f;
    const u32 upem = be16(d + head + 18);
    const i32 asc = (i16)be16(d + hhea + 4), desc = (i16)be16(d + hhea + 6);
    if (upem < 16 || upem > 16384 || asc - desc <= 0) return 0.0f;
    return (f32)upem / (f32)(asc - desc);
}
