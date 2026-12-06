#pragma once
// Markdown rendering with ImGui (text/markdown.h): a run-based line layout (words measured with the font, wrapped
// to the width, drawn with the draw list) so the same code both measures heights for virtualized lists and draws.
// Bold = g_fonts.bold, italic = sheared glyphs, inline code / code blocks in g_fonts.mono with highlighting, links
// (hover underline; a click opens them, md_open_link), tables through ImGui tables, lists, task boxes, quotes.
#include "imgui.h"
#include "ce/highlight.h"
#include "text/markdown.h"
#include "text/md_sync.h"

// A parsed + highlighted document. Cached by caller key: reparsed only when the text changed (length / ends), so a
// streaming message is reparsed once per new chunk, not per frame.
struct MdCached {
    u64 key;
    u32 len;
    u64 sig;                // hash of the text's ends
    u32 last_used;          // frame
    MdDoc doc;
    Vec<HlSpan> hl;         // spans of all code blocks
    Vec<u32> hl_first;      // per block id: first span in hl (code blocks only)
    Vec<u32> hl_count;
};
const MdCached* md_cache_get(u64 key, const char* text, u32 len);
const MdCached* md_cache_peek(u64 key, const char* text, u32 len);

struct MdDrawOpts {
    ImVec4 color;           // body text; w == 0 -> theme text
    f32 scale;              // body size factor; 0 -> 1
    Vec<MdSyncAnchor>* anchors;     // optional: filled with content-relative Y spans of rendered blocks/rows
    f32* tail_w;            // optional: last-line width when the last block is a paragraph (-1 otherwise)
    f32* tail_h;            // optional: height of that last line
};

// Lays out the document at screen position `pos`, wrapped to `width`; draws it unless measure_only. Returns the
// height; *max_w gets the widest line. Draw mode submits ImGui items (tables, Copy buttons) at their positions.
f32 md_draw(const MdCached* c, ImVec2 pos, f32 width, bool measure_only, const MdDrawOpts* opts = nullptr, f32* max_w = nullptr);

// Unformatted text with the same wrapping (words, then characters).
f32 md_draw_plain(const char* text, u32 len, ImFont* font, f32 size, ImU32 color, ImVec2 pos, f32 width, bool measure_only,
                  f32* max_w = nullptr);
// Highlighted monospace text (char-wrapped lines), e.g. tool arguments / output. lang = HlLang.
f32 md_draw_code(const char* text, u32 len, u8 lang, f32 size, ImVec2 pos, f32 width, bool measure_only);

// A click on a link (app/md_links.cpp): http(s):// / mailto: open with the shell (Ctrl+click / in_browser opens
// http(s):// in the integrated Browser panel), local file paths (relative ones against the active chat's folder)
// open by type, images in the image viewer; anything else is refused (model output is untrusted,
// text/link_target.h). Returns false when refused or it failed.
bool md_open_link(const char* url, u32 len, bool in_browser = false);
// Hover text for a link: where it goes, or why it doesn't open.
void md_link_tooltip(const char* url, u32 len, char* out, u32 cap);
// Body font size in pixels (current ImGui font size, rounded).
f32 md_body_size();
