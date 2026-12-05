// Pure piecewise-linear middle-of-viewport Markdown split scroll sync (text/md_sync.h).
#include "text/md_sync.h"
#include <math.h>

static f32 clampf(f32 v, f32 lo, f32 hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

void md_sync_begin(Vec<MdSyncPoint>* pts) {
    if (!pts) return;
    pts->count = 0;
    const MdSyncPoint p = { 0.0f, 0.0f };
    vec_push(pts, p);
}

void md_sync_add(Vec<MdSyncPoint>* pts, f32 raw_y, f32 prev_y) {
    if (!pts) return;
    if (raw_y < 0.0f) raw_y = 0.0f;
    if (prev_y < 0.0f) prev_y = 0.0f;
    if (pts->count > 0) {
        const MdSyncPoint& last = pts->data[pts->count - 1];
        if (raw_y < last.raw_y) raw_y = last.raw_y;
        if (prev_y < last.prev_y) prev_y = last.prev_y;
        if (fabsf(raw_y - last.raw_y) < 0.25f && fabsf(prev_y - last.prev_y) < 0.25f) return;
    }
    const MdSyncPoint p = { raw_y, prev_y };
    vec_push(pts, p);
}

void md_sync_finish(Vec<MdSyncPoint>* pts, f32 raw_doc_h, f32 raw_total_h, f32 prev_doc_h, f32 prev_total_h) {
    if (!pts) return;
    if (pts->count == 0) md_sync_begin(pts);
    md_sync_add(pts, raw_doc_h, prev_doc_h);
    if (raw_total_h < raw_doc_h) raw_total_h = raw_doc_h;
    if (prev_total_h < prev_doc_h) prev_total_h = prev_doc_h;
    md_sync_add(pts, raw_total_h, prev_total_h);
}

static f32 map_axis(const MdSyncPoint* pts, u32 n, f32 src, bool forward) {
    if (!pts || n == 0) return src;
    auto s_of = [&](u32 i) { return forward ? pts[i].raw_y : pts[i].prev_y; };
    auto d_of = [&](u32 i) { return forward ? pts[i].prev_y : pts[i].raw_y; };

    if (n == 1 || src <= s_of(0)) return d_of(0);
    if (src >= s_of(n - 1)) return d_of(n - 1);

    // Binary search for the first index hi with s_of(hi) >= src.
    u32 lo = 0, hi = n - 1;
    while (lo + 1 < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        if (s_of(mid) < src) lo = mid;
        else hi = mid;
    }

    // If multiple consecutive points share the exact source coordinate (a vertical step),
    // interpolate across the plateau or pick its midpoint if src matches it.
    if (fabsf(s_of(hi) - src) < 0.001f) {
        u32 a = hi;
        while (a > 0 && fabsf(s_of(a - 1) - src) < 0.001f) --a;
        u32 b = hi;
        while (b + 1 < n && fabsf(s_of(b + 1) - src) < 0.001f) ++b;
        return 0.5f * (d_of(a) + d_of(b));
    }

    const f32 s0 = s_of(lo), s1 = s_of(hi);
    const f32 d0 = d_of(lo), d1 = d_of(hi);
    const f32 span = s1 - s0;
    if (span <= 0.0001f) return 0.5f * (d0 + d1);
    const f32 t = clampf((src - s0) / span, 0.0f, 1.0f);
    return d0 + (d1 - d0) * t;
}

f32 md_sync_map_to_preview(const MdSyncPoint* pts, u32 n, f32 raw_y) {
    return map_axis(pts, n, raw_y, true);
}

f32 md_sync_map_to_raw(const MdSyncPoint* pts, u32 n, f32 prev_y) {
    return map_axis(pts, n, prev_y, false);
}

f32 md_sync_anchor_frac(f32 scroll, f32 max_scroll, f32 view_h) {
    if (max_scroll <= 1.0f) return 0.0f;
    scroll = clampf(scroll, 0.0f, max_scroll);
    if (view_h <= 1.0f || max_scroll <= view_h) return scroll / max_scroll;
    const f32 half = view_h * 0.5f;
    if (scroll < half) return 0.5f * (scroll / half);
    if (scroll > max_scroll - half) return 0.5f + 0.5f * ((scroll - (max_scroll - half)) / half);
    return 0.5f;
}

static f32 scroll_axis(const MdSyncPoint* pts, u32 n, f32 src_scroll, f32 src_max, f32 dst_max, f32 view_h, bool forward) {
    if (dst_max <= 0.5f || src_max <= 0.5f) return 0.0f;
    src_scroll = clampf(src_scroll, 0.0f, src_max);
    if (!pts || n < 2) return clampf((src_scroll / src_max) * dst_max, 0.0f, dst_max);

    const f32 half = view_h > 1.0f ? view_h * 0.5f : 0.0f;
    auto mid_target = [&](f32 s) {
        const f32 dst_anchor = map_axis(pts, n, s + half, forward);
        return clampf(dst_anchor - half, 0.0f, dst_max);
    };

    if (half <= 0.5f) return mid_target(src_scroll);

    // Short document: top and bottom ramps meet at the scroll midpoint so 0 -> 0, mid -> middle-aligned, max -> max.
    if (src_max <= view_h) {
        const f32 mid_s = src_max * 0.5f;
        const f32 dst_mid = mid_target(mid_s);
        if (src_scroll <= mid_s) {
            return mid_s > 0.0f ? (src_scroll / mid_s) * dst_mid : 0.0f;
        }
        const f32 t = (src_scroll - mid_s) / (src_max - mid_s);
        return dst_mid + t * (dst_max - dst_mid);
    }

    // Normal document: exact middle-of-viewport alignment across [half, src_max - half],
    // with monotonic ramps into top (0 -> 0) and bottom (src_max -> dst_max).
    if (src_scroll < half) {
        const f32 dst_top = mid_target(half);
        return (src_scroll / half) * dst_top;
    }
    const f32 bot_s = src_max - half;
    if (src_scroll > bot_s) {
        const f32 dst_bot = mid_target(bot_s);
        const f32 t = (src_scroll - bot_s) / half;
        return dst_bot + t * (dst_max - dst_bot);
    }
    return mid_target(src_scroll);
}

f32 md_sync_scroll_raw_to_preview(const MdSyncPoint* pts, u32 n, f32 raw_scroll, f32 raw_max, f32 prev_max, f32 view_h) {
    return scroll_axis(pts, n, raw_scroll, raw_max, prev_max, view_h, true);
}

f32 md_sync_scroll_preview_to_raw(const MdSyncPoint* pts, u32 n, f32 prev_scroll, f32 prev_max, f32 raw_max, f32 view_h) {
    return scroll_axis(pts, n, prev_scroll, prev_max, raw_max, view_h, false);
}
