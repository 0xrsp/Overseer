#pragma once
// Terminal colors: One Half Dark / One Half Light ANSI palettes with the default fg / bg, cursor and selection taken
// from the app theme (theme.h), so the terminal sits in the panel like a code block. UI thread only.
#include "core/types.h"

struct ColorScheme {
    u32 fg, bg, cursor, selection;      // 0xRRGGBB
    u32 ansi[16];                       // 0xRRGGBB: black, red, green, yellow, blue, magenta, cyan, white, then bright
};

// The scheme for the current theme (rebuilt when the theme changes).
const ColorScheme* term_scheme_current();

// Tagged Term color (term.h) → 0xRRGGBB. `is_fg` picks the default fg vs bg; `bold` maps palette 0..7 to 8..15.
u32 term_scheme_resolve(const ColorScheme* s, u32 color, bool is_fg, bool bold);
