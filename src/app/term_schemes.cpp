// Terminal colors (palettes from sane-win-term's scheme table: One Half Dark / Light, publicly documented) and
// tagged-color resolution.
#include "app/term_schemes.h"
#include "app/theme.h"
#include "term/term.h"

static const u32 ANSI_DARK[16] = { 0x282C34, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xDCDFE4,
                                   0x5A6374, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xFFFFFF };
static const u32 ANSI_LIGHT[16] = { 0x383A42, 0xE45649, 0x50A14F, 0xC18301, 0x0184BC, 0xA626A4, 0x0997B3, 0xFAFAFA,
                                    0x4F525D, 0xDF6C75, 0x6A9C46, 0xB08A2E, 0x3B82D6, 0xC577DD, 0x2E9CAF, 0xFFFFFF };

static u32 rgb_of(ImVec4 c) {
    auto ch = [](f32 v) { return (u32)(v < 0.0f ? 0.0f : v > 1.0f ? 255.0f : v * 255.0f + 0.5f); };
    return (ch(c.x) << 16) | (ch(c.y) << 8) | ch(c.z);
}

const ColorScheme* term_scheme_current() {
    static ColorScheme s;
    static bool built, built_dark;
    static u32 built_bg, built_fg, built_accent;
    const bool dark = theme_is_dark();
    const u32 bg = rgb_of(g_pal.code_bg), fg = rgb_of(g_pal.on_surface), accent = rgb_of(g_pal.primary);
    if (built && built_dark == dark && built_bg == bg && built_fg == fg && built_accent == accent) return &s;
    built = true;
    built_dark = dark;
    built_bg = bg;
    built_fg = fg;
    built_accent = accent;
    const u32* ansi = dark ? ANSI_DARK : ANSI_LIGHT;
    for (u32 i = 0; i < 16; ++i) s.ansi[i] = ansi[i];
    s.bg = bg;
    s.fg = fg;
    s.cursor = accent;
    s.selection = accent;
    // "Black" / "white" that would vanish on the theme's background follow the theme instead.
    if (dark) s.ansi[0] = 0x3A3F4B;
    else s.ansi[7] = 0x9EA1A8;
    return &s;
}

// xterm 256-color palette above the 16 scheme colors: 6×6×6 cube, then a 24-step gray ramp.
static u32 palette_256(u32 i) {
    if (i >= 232) {
        const u32 v = 8 + 10 * (i - 232);
        return (v << 16) | (v << 8) | v;
    }
    static const u8 LEVEL[6] = { 0, 95, 135, 175, 215, 255 };
    const u32 c = i - 16;
    return ((u32)LEVEL[c / 36] << 16) | ((u32)LEVEL[(c / 6) % 6] << 8) | LEVEL[c % 6];
}

u32 term_scheme_resolve(const ColorScheme* s, u32 color, bool is_fg, bool bold) {
    switch (color_tag(color)) {
        case COLOR_TAG_RGB: return color & 0xFFFFFF;
        case COLOR_TAG_INDEX: {
            u32 i = color & 0xFF;
            if (bold && i < 8) i += 8;
            return i < 16 ? s->ansi[i] : palette_256(i);
        }
        default: return is_fg ? s->fg : s->bg;
    }
}
