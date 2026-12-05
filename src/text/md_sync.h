#pragma once
// Pure piecewise-linear, middle-of-viewport scroll sync between raw Markdown source and rendered preview (no Win32).
#include "zc/vec.h"

// One rendered block/row anchor produced during Markdown layout: maps 0-based source lines [src_line, src_end_line)
// to preview content-relative vertical span [y0, y1] (relative to the preview draw origin).
struct MdSyncAnchor {
    u32 src_line;
    u32 src_end_line;
    f32 y0;
    f32 y1;
};

// Monotonic control point mapping raw-editor content Y to preview content Y.
struct MdSyncPoint {
    f32 raw_y;
    f32 prev_y;
};

void md_sync_begin(Vec<MdSyncPoint>* pts);
void md_sync_add(Vec<MdSyncPoint>* pts, f32 raw_y, f32 prev_y);
void md_sync_finish(Vec<MdSyncPoint>* pts, f32 raw_doc_h, f32 raw_total_h, f32 prev_doc_h, f32 prev_total_h);

f32 md_sync_map_to_preview(const MdSyncPoint* pts, u32 n, f32 raw_y);
f32 md_sync_map_to_raw(const MdSyncPoint* pts, u32 n, f32 prev_y);

// Viewport anchor fraction in [0, 1]: 0.5 (vertical middle of the pane) throughout the body of the document,
// smoothly ramping to 0 at the very top and 1 at the very bottom so both ends align cleanly.
f32 md_sync_anchor_frac(f32 scroll, f32 max_scroll, f32 view_h);

f32 md_sync_scroll_raw_to_preview(const MdSyncPoint* pts, u32 n, f32 raw_scroll, f32 raw_max, f32 prev_max, f32 view_h);
f32 md_sync_scroll_preview_to_raw(const MdSyncPoint* pts, u32 n, f32 prev_scroll, f32 prev_max, f32 raw_max, f32 view_h);
