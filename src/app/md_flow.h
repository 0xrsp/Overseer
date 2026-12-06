#pragma once
// Run-based line layout shared by the markdown renderer and the chat view (app/md_render.h): a pen moves along
// lines between x0 and x1; text runs are split at spaces (characters when a word doesn't fit a line) and drawn
// with the draw list. With dl == null the same code only measures.
#include "app/md_render.h"

struct MdFlow {
    ImDrawList* dl;         // null: measure only
    f32 x0, x1;             // line extent (screen x)
    f32 x, y;               // pen x; top of the current line
    f32 line_h;             // line height
    f32 base;               // baseline offset from the line top
    f32 max_x;              // right end of the widest line
    f32 last_x;             // right end of the last non-space glyph on the current line
    bool empty_line;        // nothing drawn on the current line yet
    u8 wrap;                // SelWrap (text/text_sel.h): how the current line started
};

struct MdRun {
    ImFont* font;
    f32 size;               // pixels
    ImU32 color;
    ImU32 bg;               // inline code background; 0 = none
    bool italic, strike;
    const void* link_owner; // link identity for hover / click (with link)
    u32 link;               // 0 = not a link
    const char* url;        // link target (not NUL-terminated)
    u32 url_len;
};

void flow_begin(MdFlow* f, ImDrawList* dl, f32 x0, f32 x1, f32 y, f32 size, f32 line_factor = 1.45f);
void flow_newline(MdFlow* f);
void flow_text(MdFlow* f, const MdRun* r, const char* b, const char* e);
f32 flow_end(MdFlow* f);    // y below the last line
f32 text_width(ImFont* font, f32 size, const char* b, const char* e);
f32 font_ascent(ImFont* font, f32 size);
inline f32 px(f32 v) { return (f32)(i32)(v + 0.5f); }
ImU32 col32(ImVec4 c, f32 alpha = 1.0f);
// Hover / click of a link piece (screen rect); underlines when it was hovered last frame.
bool flow_link_hovered(const void* owner, u32 link);
// Screen y range of the draw list's clip rect, outside which callers lay text out without drawing it. Unbounded
// while a text selection is being copied (app/text_select.h), so off-screen selected text is visited too.
f32 flow_clip_top(ImDrawList* dl);
f32 flow_clip_bottom(ImDrawList* dl);
