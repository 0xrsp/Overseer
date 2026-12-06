// Custom vector icon glyphs (app/font_icons.h): U+F8F0 (ICON_UNARCHIVE), matching Segoe Fluent Icons' U+E7B8
// (Package: 2048-unit grid, 128-unit stroke, lid + rounded box) with an upward arrow inside the box.
#include "app/font_icons.h"
#include "zc/types.h"
#include "imgui_internal.h"
#include <math.h>
#include <string.h>

namespace {

constexpr u32 CP_UNARCHIVE = 0xF8F0;

static f32 hypot2(f32 x, f32 y) { return sqrtf(x * x + y * y); }

// Signed distance to an axis-aligned box [x0..x1, y0..y1] with per-corner radii (screen Y down, 0..2048 grid).
static f32 sd_round_box(f32 px, f32 py, f32 x0, f32 y0, f32 x1, f32 y1, f32 r_tl, f32 r_tr, f32 r_br, f32 r_bl) {
    const f32 qx = px - 0.5f * (x0 + x1), qy = py - 0.5f * (y0 + y1);
    const f32 hx = 0.5f * (x1 - x0), hy = 0.5f * (y1 - y0);
    const f32 r = qx > 0.0f ? (qy > 0.0f ? r_br : r_tr) : (qy > 0.0f ? r_bl : r_tl);
    const f32 ax = fabsf(qx) - hx + r, ay = fabsf(qy) - hy + r;
    const f32 out = hypot2(ax > 0.0f ? ax : 0.0f, ay > 0.0f ? ay : 0.0f);
    const f32 m = ax > ay ? ax : ay;
    return out + (m < 0.0f ? m : 0.0f) - r;
}

static f32 sd_segment(f32 px, f32 py, f32 ax, f32 ay, f32 bx, f32 by) {
    const f32 vx = bx - ax, vy = by - ay;
    const f32 wx = px - ax, wy = py - ay;
    const f32 d2 = vx * vx + vy * vy;
    f32 t = d2 > 0.0f ? (wx * vx + wy * vy) / d2 : 0.0f;
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    return hypot2(wx - t * vx, wy - t * vy);
}

// U+E7B8 archive box + lid outline (stroke = 128) with a centered upward arrow inside the box cavity.
static f32 sd_unarchive(f32 u, f32 v) {
    constexpr f32 T = 128.0f, HALF_T = 64.0f;
    const f32 lid_out = sd_round_box(u, v, 0.0f, 0.0f, 2048.0f, 640.0f, 192.0f, 192.0f, 160.0f, 160.0f);
    const f32 lid_in = sd_round_box(u, v, T, T, 2048.0f - T, 640.0f - T, 64.0f, 64.0f, 48.0f, 48.0f);
    const f32 lid = lid_out > -lid_in ? lid_out : -lid_in;

    const f32 body_out = sd_round_box(u, v, T, 640.0f - T, 2048.0f - T, 2048.0f, 0.0f, 0.0f, 448.0f, 448.0f);
    const f32 body_in = sd_round_box(u, v, 2.0f * T, 640.0f, 2048.0f - 2.0f * T, 2048.0f - T, 0.0f, 0.0f, 320.0f, 320.0f);
    const f32 body = body_out > -body_in ? body_out : -body_in;
    const f32 box = lid < body ? lid : body;

    constexpr f32 CX = 1024.0f, TIP_Y = 840.0f, WING = 336.0f, BOT_Y = 1720.0f;
    const f32 stem = sd_segment(u, v, CX, TIP_Y + HALF_T * 0.25f, CX, BOT_Y) - HALF_T;
    const f32 wl = sd_segment(u, v, CX, TIP_Y, CX - WING, TIP_Y + WING) - HALF_T;
    const f32 wr = sd_segment(u, v, CX, TIP_Y, CX + WING, TIP_Y + WING) - HALF_T;
    const f32 wings = wl < wr ? wl : wr;
    const f32 arrow = stem < wings ? stem : wings;
    return box < arrow ? box : arrow;
}

static int src_glyph_index(ImFontAtlas*, ImFontConfig*, ImWchar c) {
    return (u32)c == CP_UNARCHIVE ? (int)CP_UNARCHIVE : 0;
}

static bool src_contains(ImFontAtlas*, ImFontConfig*, int glyph_index) {
    return glyph_index == (int)CP_UNARCHIVE;
}

static bool baked_load_glyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void*, int glyph_index,
                             ImFontGlyph* out_glyph, float* out_advance_x) {
    if (glyph_index != (int)CP_UNARCHIVE) return false;
    const f32 scale = src->ExtraSizeScale > 0.0f ? src->ExtraSizeScale : 1.0f;
    const f32 adv = scale * baked->Size;
    if (out_advance_x) {
        *out_advance_x = adv;
        return true;
    }
    const f32 density = src->RasterizerDensity * baked->RasterizerDensity;
    f32 px_size = adv * density;
    if (px_size < 4.0f) px_size = 4.0f;
    if (px_size > 512.0f) px_size = 512.0f;

    // Odd bitmap width puts u = 1024 (the arrow stem) at the exact center of column `half_w` at every size.
    const i32 half_w = (i32)ceilf(px_size * 0.5f) + 1;
    const i32 gw = half_w * 2 + 1;
    const i32 gh = (i32)ceilf(px_size) + 3;
    const f32 step = 2048.0f / px_size;

    ImVector<unsigned char>& tmp = atlas->Builder->TempBuffer;
    tmp.resize(gw * gh);
    u8* raw = tmp.Data;
    i32 ix0 = gw, iy0 = gh, ix1 = 0, iy1 = 0;

    constexpr i32 SS = 6;
    constexpr f32 INV_SS = 1.0f / (f32)SS;
    for (i32 y = 0; y < gh; ++y) {
        for (i32 x = 0; x < gw; ++x) {
            u32 hit = 0;
            for (i32 sy = 0; sy < SS; ++sy) {
                const f32 v = ((f32)y - 1.0f + ((f32)sy + 0.5f) * INV_SS) * step;
                if (v < -128.0f || v > 2176.0f) continue;
                for (i32 sx = 0; sx < SS; ++sx) {
                    const f32 u = 1024.0f + ((f32)(x - half_w) - 0.5f + ((f32)sx + 0.5f) * INV_SS) * step;
                    if (sd_unarchive(u, v) <= 0.0f) ++hit;
                }
            }
            const u8 a = (u8)((hit * 255u + (SS * SS) / 2u) / (SS * SS));
            raw[y * gw + x] = a;
            if (a) {
                if (x < ix0) ix0 = x;
                if (x + 1 > ix1) ix1 = x + 1;
                if (y < iy0) iy0 = y;
                if (y + 1 > iy1) iy1 = y + 1;
            }
        }
    }

    out_glyph->AdvanceX = adv;
    if (ix0 >= ix1 || iy0 >= iy1) return true;

    const i32 w = ix1 - ix0, h = iy1 - iy0;
    const ImFontAtlasRectId pack_id = ImFontAtlasPackAddRect(atlas, w, h);
    if (pack_id == ImFontAtlasRectId_Invalid) return false;
    ImTextureRect* r = ImFontAtlasPackGetRect(atlas, pack_id);

    // Compact rows in place (w <= gw, iy0 >= 0) before uploading to the atlas.
    for (i32 y = 0; y < h; ++y) memmove(raw + y * w, raw + (iy0 + y) * gw + ix0, (size_t)w);

    const f32 ref_size = baked->OwnerFont && baked->OwnerFont->Sources.Size ? baked->OwnerFont->Sources[0]->SizePixels : 0.0f;
    const f32 off_scale = ref_size > 0.0f ? baked->Size / ref_size : 1.0f;
    const f32 off_x = floorf(src->GlyphOffset.x * off_scale + 0.5f);
    const f32 off_y = floorf(src->GlyphOffset.y * off_scale + 0.5f) + IM_ROUND(baked->Ascent);
    const f32 x0_px = floorf(px_size * 0.5f - ((f32)half_w + 0.5f) + 0.5f);
    const f32 y0_px = -floorf(px_size + 0.5f) - 1.0f;
    const f32 inv = 1.0f / density;

    out_glyph->X0 = (x0_px + (f32)ix0) * inv + off_x;
    out_glyph->Y0 = (y0_px + (f32)iy0) * inv + off_y;
    out_glyph->X1 = (x0_px + (f32)ix1) * inv + off_x;
    out_glyph->Y1 = (y0_px + (f32)iy1) * inv + off_y;
    out_glyph->Visible = true;
    out_glyph->PackId = pack_id;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out_glyph, r, raw, ImTextureFormat_Alpha8, w);
    return true;
}

static const ImFontLoader* loader() {
    static ImFontLoader l;
    if (!l.Name) {
        l.Name = "Custom icons";
        l.FontSrcGetGlyphIndexFromCodepoint = src_glyph_index;
        l.FontSrcContainsGlyph = src_contains;
        l.FontBakedLoadGlyph = baked_load_glyph;
    }
    return &l;
}

}  // namespace

void font_icons_add(f32 ref_size, const ImFontConfig* icon_cfg) {
    static const ImWchar RANGES[] = { CP_UNARCHIVE, CP_UNARCHIVE, 0 };
    ImFontConfig cfg = icon_cfg ? *icon_cfg : ImFontConfig();
    cfg.MergeMode = true;
    cfg.PixelSnapH = true;
    cfg.SizePixels = ref_size;
    cfg.GlyphRanges = RANGES;
    cfg.FontLoader = loader();
    strcpy_s(cfg.Name, "Custom icons");
    ImGui::GetIO().Fonts->AddFont(&cfg);
}
