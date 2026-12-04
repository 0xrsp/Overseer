#pragma once
// DirectWrite fallback font source for ImGui (an ImFontLoader): code points the UI / mono fonts lack are rendered by
// DirectWrite + Direct2D with the best installed font (text/font_fallback.h: Noto first when installed, then Segoe UI
// Emoji / Yu Gothic UI / Microsoft YaHei UI / JhengHei UI / Malgun Gothic, then the system fallback). Color glyphs
// (COLR / bitmap emoji) become colored atlas glyphs, the rest alpha glyphs tinted like text. Glyphs are rasterized
// lazily on first use and cached by ImGui's dynamic atlas; DirectWrite starts on the first glyph, not at startup.
#include "core/types.h"

// Merges the fallback into the font added last (call after its other merged sources). weight: DWRITE_FONT_WEIGHT
// of the fallback glyphs (400 regular, 600 for emphasis).
void font_dwrite_add_fallback(u32 weight);
