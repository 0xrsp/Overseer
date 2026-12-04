#pragma once
// Font fallback choice for code points the UI / mono fonts lack (app/font_dwrite.cpp renders them with DirectWrite):
// which script class a code point belongs to, which installed families to try for it, and the main font's em size
// (from its TTF tables) so fallback glyphs match its text size. Pure (no Windows); tests/test_font_fallback.cpp.
#include "core/types.h"

enum FallbackClass : u8 {
    FB_NONE,        // anything else: DirectWrite's system fallback picks the font
    FB_IGNORE,      // default-ignorable (variation selectors, ZWJ / ZWNJ, tags, BOM): zero-width, nothing drawn
    FB_EMOJI,       // emoji: color emoji fonts
    FB_SYMBOL,      // symbols that also have an emoji form but are meant as text (✔ ⚙ ▶ ♥): monochrome symbol fonts
    FB_JA,          // kana (and Han for Japanese readers)
    FB_KO,          // Hangul (and Han for Korean readers)
    FB_SC,          // Han for Simplified Chinese readers (also the default for Han)
    FB_TC,          // Bopomofo (and Han for Traditional Chinese readers)
    FB_HAN,         // Han ideographs / CJK punctuation: resolved to FB_JA / KO / SC / TC by the reader's languages
    FB_COUNT
};

// Script class of `cp`. Emoji: Emoji_Presentation code points, the pictographic blocks of plane 1 and a few
// text-default symbols that are nearly always written as emoji (❤ ☀ ✈ ⚠ ...). Arrows, checks, geometric shapes,
// suits, ⚙ stay text (FB_SYMBOL): they are tinted with the text color.
FallbackClass fallback_class(u32 cp);

// Code point ranges (pairs, inclusive, 0-terminated; ≤ 32 pairs) the main UI / mono fonts must not serve, so emoji
// they happen to have a monochrome glyph for (Inter's ❤ ☀ ⚠) come from the color emoji font. The symbol blocks
// they cover go whole to the fallback, which keeps their text-style members (✓ ★ ♥) monochrome.
const u32* fallback_main_exclude_ranges();

// Han preference from the reader's BCP-47 language tags in priority order (Windows preferred UI languages, then the
// user locale): the first ja / ko / zh-Hant (TW, HK, MO) / zh tag decides; none → FB_SC (widest Han coverage).
FallbackClass fallback_han_pref(const char* const* tags, u32 count);

// Family names to try, best first (Noto when installed, then the Windows fonts), and the locale for glyph variants.
// FB_NONE / FB_IGNORE / FB_HAN: no families (count 0); FB_HAN must be resolved with fallback_han_pref first.
const char* const* fallback_families(FallbackClass c, u32* count);
const char* fallback_locale(FallbackClass c);        // "ja-jp", "ko-kr", "zh-cn", "zh-tw"; null = the user's

// unitsPerEm / (hhea ascender - descender) of font `font_no` in a TTF / OTF / TTC: ImGui sizes stb_truetype fonts by
// that height, so em size in px = font size × this. 0 when the data is malformed.
f32 ttf_em_per_height(const void* data, u32 size, u32 font_no);
