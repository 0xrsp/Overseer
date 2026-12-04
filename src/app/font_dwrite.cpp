// DirectWrite fallback font source (app/font_dwrite.h). Per missing code point: pick a family (font_fallback.h
// class → installed family that has the character, else DirectWrite's system fallback through the layout), lay the
// character out with IDWriteTextLayout, draw it twice with Direct2D into a WIC bitmap (white and black brush, color
// fonts enabled) and compare: same pixels for both brushes = a color glyph (RGBA, untinted), brush-colored = an
// alpha glyph tinted with the text color. COM objects are raw interfaces, released explicitly; UI thread only.
#include "app/font_dwrite.h"
#include "text/font_fallback.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <windows.h>
#include <dwrite.h>
#include <d2d1_1.h>
#include <wincodec.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 FAMILIES_MAX = 8;
constexpr f32 EM_MAX = 1024.0f;         // rasterization cap (ImGui's own size cap is 512 px × density)

struct DwFamily {
    IDWriteFontFamily* family;
    IDWriteFont* font[2];               // regular, emphasis (resolved on first use)
    wchar_t name[40];
};

struct DwState {
    bool tried, ok;
    IDWriteFactory* dw;
    ID2D1Factory1* d2d;
    IWICImagingFactory* wic;
    IDWriteFontCollection* fonts;
    DwFamily families[FB_COUNT][FAMILIES_MAX];
    u32 family_count[FB_COUNT];
    FallbackClass han;                  // FB_HAN resolved for this reader
    wchar_t locale[LOCALE_NAME_MAX_LENGTH];
    // Scratch canvas, grown on demand.
    IWICBitmap* bitmap;
    ID2D1RenderTarget* target;
    ID2D1SolidColorBrush* white;
    ID2D1SolidColorBrush* black;
    u32 canvas_w, canvas_h;
    // Last text format (glyphs of one size and family come in runs).
    IDWriteTextFormat* format;
    const wchar_t* format_family;
    u32 format_weight;
    f32 format_em;
    const char* format_locale;
};

struct SrcData {
    u32 weight;
    f32 em_per_height;                  // em size / ImGui font size of the font's main source
};

}  // namespace

static DwState s_dw;

template <typename T> static void release(T** p) {
    if (*p) {
        (*p)->Release();
        *p = nullptr;
    }
}

// ---- setup -------------------------------------------------------------------------------------------------

static void utf8_to_wide(const char* s, wchar_t* out, u32 cap) {
    out[0] = 0;
    if (s && !MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap)) out[0] = 0;
}

static void resolve_families() {
    for (u32 c = 0; c < FB_COUNT; ++c) {
        u32 n = 0;
        const char* const* names = fallback_families((FallbackClass)c, &n);
        for (u32 i = 0; i < n && s_dw.family_count[c] < FAMILIES_MAX; ++i) {
            DwFamily* f = &s_dw.families[c][s_dw.family_count[c]];
            utf8_to_wide(names[i], f->name, ARRAY_COUNT(f->name));
            UINT32 index = 0;
            BOOL exists = FALSE;
            if (!f->name[0] || FAILED(s_dw.fonts->FindFamilyName(f->name, &index, &exists)) || !exists) continue;
            if (FAILED(s_dw.fonts->GetFontFamily(index, &f->family))) continue;
            ++s_dw.family_count[c];
        }
    }
}

// Han preference: the user's preferred UI languages (multi-string), then the user locale.
static void resolve_han() {
    char tags[16][LOCALE_NAME_MAX_LENGTH];
    const char* ptrs[16];
    u32 n = 0;
    wchar_t buf[512];
    ULONG count = 0, len = ARRAY_COUNT(buf);
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buf, &len)) {
        for (const wchar_t* p = buf; *p && n < 15; p += wcslen(p) + 1) {
            if (!WideCharToMultiByte(CP_UTF8, 0, p, -1, tags[n], LOCALE_NAME_MAX_LENGTH, nullptr, nullptr)) continue;
            ptrs[n] = tags[n];
            ++n;
        }
    }
    if (GetUserDefaultLocaleName(s_dw.locale, LOCALE_NAME_MAX_LENGTH) &&
        WideCharToMultiByte(CP_UTF8, 0, s_dw.locale, -1, tags[n], LOCALE_NAME_MAX_LENGTH, nullptr, nullptr)) {
        ptrs[n] = tags[n];
        ++n;
    } else {
        wcscpy_s(s_dw.locale, L"en-us");
    }
    s_dw.han = fallback_han_pref(ptrs, n);
}

static bool dw_init() {
    if (s_dw.tried) return s_dw.ok;
    s_dw.tried = true;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&s_dw.dw))) return false;
    D2D1_FACTORY_OPTIONS opt = {};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opt, (void**)&s_dw.d2d)))
        return false;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory),
                                (void**)&s_dw.wic)))
        return false;
    if (FAILED(s_dw.dw->GetSystemFontCollection(&s_dw.fonts, FALSE))) return false;
    resolve_families();
    resolve_han();
    s_dw.ok = true;
    return true;
}

static void canvas_drop() {
    release(&s_dw.white);
    release(&s_dw.black);
    release(&s_dw.target);
    release(&s_dw.bitmap);
}

static bool canvas_reserve(u32 w, u32 h) {
    if (s_dw.target && w <= s_dw.canvas_w && h <= s_dw.canvas_h) return true;
    canvas_drop();
    if (w < s_dw.canvas_w) w = s_dw.canvas_w;
    if (h < s_dw.canvas_h) h = s_dw.canvas_h;
    w = (w + 63) & ~63u;
    h = (h + 63) & ~63u;
    s_dw.canvas_w = s_dw.canvas_h = 0;
    if (FAILED(s_dw.wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &s_dw.bitmap))) return false;
    D2D1_RENDER_TARGET_PROPERTIES props = {};
    props.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    props.dpiX = props.dpiY = 96.0f;
    if (FAILED(s_dw.d2d->CreateWicBitmapRenderTarget(s_dw.bitmap, &props, &s_dw.target))) return false;
    s_dw.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    const D2D1_COLOR_F white = { 1, 1, 1, 1 }, black = { 0, 0, 0, 1 };
    if (FAILED(s_dw.target->CreateSolidColorBrush(&white, nullptr, &s_dw.white)) ||
        FAILED(s_dw.target->CreateSolidColorBrush(&black, nullptr, &s_dw.black)))
        return false;
    s_dw.canvas_w = w;
    s_dw.canvas_h = h;
    return true;
}

// ---- font choice -----------------------------------------------------------------------------------------

static bool family_has(DwFamily* f, u32 weight, u32 cp) {
    IDWriteFont** font = &f->font[weight >= 550 ? 1 : 0];
    if (!*font && FAILED(f->family->GetFirstMatchingFont((DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STRETCH_NORMAL,
                                                          DWRITE_FONT_STYLE_NORMAL, font)))
        return false;
    BOOL has = FALSE;
    return SUCCEEDED((*font)->HasCharacter(cp, &has)) && has;
}

// Family name for `cp` (null = let the system fallback decide) and the locale for its glyph variants.
static const wchar_t* pick_family(FallbackClass cls, u32 weight, u32 cp, const char** locale) {
    *locale = nullptr;
    if (cls == FB_NONE) return nullptr;
    FallbackClass order[5] = { cls == FB_HAN ? s_dw.han : cls, FB_COUNT, FB_COUNT, FB_COUNT, FB_COUNT };
    if (cls != FB_EMOJI && cls != FB_SYMBOL) {      // CJK: the other CJK families for what the preferred ones lack
        static const FallbackClass CJK[] = { FB_SC, FB_TC, FB_JA, FB_KO };
        u32 n = 1;
        for (FallbackClass c : CJK)
            if (c != order[0]) order[n++] = c;
    }
    for (FallbackClass c : order) {
        if (c == FB_COUNT) break;
        for (u32 i = 0; i < s_dw.family_count[c]; ++i) {
            DwFamily* f = &s_dw.families[c][i];
            if (!family_has(f, cls == FB_EMOJI ? 400 : weight, cp)) continue;
            *locale = fallback_locale(c);
            return f->name;
        }
    }
    return nullptr;
}

static IDWriteTextFormat* get_format(const wchar_t* family, u32 weight, f32 em, const char* locale) {
    if (s_dw.format && s_dw.format_family == family && s_dw.format_weight == weight && s_dw.format_em == em &&
        s_dw.format_locale == locale)
        return s_dw.format;
    release(&s_dw.format);
    wchar_t loc[LOCALE_NAME_MAX_LENGTH];
    if (locale) utf8_to_wide(locale, loc, ARRAY_COUNT(loc));
    else wcscpy_s(loc, s_dw.locale);
    // No family (system fallback): Segoe UI as the base, DirectWrite maps whatever it lacks.
    if (FAILED(s_dw.dw->CreateTextFormat(family ? family : L"Segoe UI", nullptr, (DWRITE_FONT_WEIGHT)weight,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, em, loc, &s_dw.format)))
        return nullptr;
    s_dw.format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    s_dw.format_family = family;
    s_dw.format_weight = weight;
    s_dw.format_em = em;
    s_dw.format_locale = locale;
    return s_dw.format;
}

// ---- rasterization ---------------------------------------------------------------------------------------

namespace {
struct Ink {
    i32 x0, y0, x1, y1;         // bounding box of the drawn pixels (in the white copy)
    bool colored;
};
}  // namespace

// White copy at (0, 0), black copy at (half, 0); both w × h.
static Ink scan(const u8* px, u32 stride, u32 w, u32 h, u32 half) {
    Ink ink = { (i32)w, (i32)h, 0, 0, false };
    for (u32 y = 0; y < h; ++y) {
        const u8* a = px + (size_t)y * stride;
        const u8* b = a + (size_t)half * 4;
        for (u32 x = 0; x < w; ++x, a += 4, b += 4) {
            if (!a[3] && !b[3]) continue;
            if ((i32)x < ink.x0) ink.x0 = (i32)x;
            if ((i32)y < ink.y0) ink.y0 = (i32)y;
            if ((i32)x >= ink.x1) ink.x1 = (i32)x + 1;
            if ((i32)y >= ink.y1) ink.y1 = (i32)y + 1;
            // Brush-colored: white copy premultiplied white (b = g = r = a), black copy black.
            // (Coverage may differ between the copies: text gamma depends on the brush.)
            const i32 alpha = a[3];
            if (abs(a[0] - alpha) > 3 || abs(a[1] - alpha) > 3 || abs(a[2] - alpha) > 3 || b[0] > 3 || b[1] > 3 || b[2] > 3)
                ink.colored = true;
        }
    }
    return ink;
}

static u8 unpremul(u8 c, u8 a) {
    const u32 v = ((u32)c * 255 + a / 2) / a;
    return (u8)(v > 255 ? 255 : v);
}

// Lays out and draws `cp`; fills out_glyph (or only *out_advance_x). False when DirectWrite failed.
static bool rasterize(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, u32 cp, ImFontGlyph* out_glyph,
                      f32* out_advance_x) {
    const SrcData* sd = (const SrcData*)src->FontLoaderData;
    const FallbackClass cls = fallback_class(cp);
    if (cls == FB_IGNORE) {
        if (out_advance_x) *out_advance_x = 0.0f;
        return true;            // zero width, not visible
    }
    if (!dw_init()) return false;
    const f32 density = src->RasterizerDensity * baked->RasterizerDensity;
    f32 em = baked->Size * sd->em_per_height * density;
    if (!(em >= 1.0f)) em = 1.0f;
    if (em > EM_MAX) em = EM_MAX;

    const char* locale = nullptr;
    const wchar_t* family = pick_family(cls, sd->weight, cp, &locale);
    IDWriteTextFormat* format = get_format(family, cls == FB_EMOJI ? 400 : sd->weight, em, locale);
    if (!format) return false;
    // The code point, with U+FE0F after emoji (text-default ones ❤ ☀ 🛠 otherwise get a monochrome glyph).
    wchar_t text[3];
    UINT32 len = 0;
    if (cp >= 0x10000) {
        text[len++] = (wchar_t)(0xD800 + ((cp - 0x10000) >> 10));
        text[len++] = (wchar_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
    } else {
        text[len++] = (wchar_t)cp;
    }
    if (cls == FB_EMOJI) text[len++] = 0xFE0F;
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(s_dw.dw->CreateTextLayout(text, len, format, 8192.0f, 8192.0f, &layout))) return false;
    DWRITE_TEXT_METRICS tm = {};
    DWRITE_LINE_METRICS lm = {};
    UINT32 lines = 0;
    if (FAILED(layout->GetMetrics(&tm)) || FAILED(layout->GetLineMetrics(&lm, 1, &lines)) || lines < 1) {
        layout->Release();
        return false;
    }
    const f32 advance = tm.widthIncludingTrailingWhitespace;
    if (out_advance_x) {
        *out_advance_x = advance / density;
        layout->Release();
        return true;
    }
    out_glyph->AdvanceX = advance / density;

    // Canvas: two copies side by side, `pad` around the layout box for ink outside it (accents, emoji overhang).
    const u32 pad = (u32)ceilf(em * 0.5f) + 2;
    const u32 w = (u32)ceilf(advance) + 2 * pad, h = (u32)ceilf(lm.height) + 2 * pad;
    if (!canvas_reserve(w * 2, h)) {
        layout->Release();
        return false;
    }
    const f32 baseline = (f32)pad + ceilf(lm.baseline);           // whole pixel
    const D2D1_POINT_2F at_white = { (f32)pad, baseline - lm.baseline }, at_black = { (f32)(w + pad), baseline - lm.baseline };
    ID2D1RenderTarget* rt = s_dw.target;
    rt->BeginDraw();
    const D2D1_COLOR_F clear = { 0, 0, 0, 0 };
    rt->Clear(&clear);
    rt->DrawTextLayout(at_white, layout, s_dw.white, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    rt->DrawTextLayout(at_black, layout, s_dw.black, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    const HRESULT drawn = rt->EndDraw();
    layout->Release();
    if (FAILED(drawn)) {
        if (drawn == D2DERR_RECREATE_TARGET) canvas_drop();
        return false;
    }

    const WICRect rect = { 0, 0, (INT)(w * 2), (INT)h };
    IWICBitmapLock* lock = nullptr;
    if (FAILED(s_dw.bitmap->Lock(&rect, WICBitmapLockRead, &lock))) return false;
    UINT stride = 0, size = 0;
    BYTE* px = nullptr;
    bool ok = SUCCEEDED(lock->GetStride(&stride)) && SUCCEEDED(lock->GetDataPointer(&size, &px)) && px &&
              (u64)stride * (h - 1) + (u64)w * 8 <= size;
    if (ok) {
        const Ink ink = scan(px, stride, w, h, w);
        if (ink.x1 > ink.x0 && ink.y1 > ink.y0) {
            const i32 gw = ink.x1 - ink.x0, gh = ink.y1 - ink.y0;
            const ImFontAtlasRectId pack_id = ImFontAtlasPackAddRect(atlas, gw, gh);
            ok = pack_id != ImFontAtlasRectId_Invalid;
            if (ok) {
                ImTextureRect* r = ImFontAtlasPackGetRect(atlas, pack_id);
                const u32 bpp = ink.colored ? 4 : 1;
                ImVector<unsigned char>& buf = atlas->Builder->TempBuffer;
                buf.resize(gw * gh * (i32)bpp);
                for (i32 y = 0; y < gh; ++y) {
                    const u8* s = px + (size_t)(ink.y0 + y) * stride + (size_t)ink.x0 * 4;
                    u8* d = buf.Data + (size_t)y * gw * bpp;
                    for (i32 x = 0; x < gw; ++x, s += 4) {
                        if (!ink.colored) {
                            *d++ = s[3];
                            continue;
                        }
                        const u8 a = s[3];      // PBGRA → straight RGBA (IM_COL32 byte order)
                        d[0] = a ? unpremul(s[2], a) : 0;
                        d[1] = a ? unpremul(s[1], a) : 0;
                        d[2] = a ? unpremul(s[0], a) : 0;
                        d[3] = a;
                        d += 4;
                    }
                }
                const f32 inv = 1.0f / density;
                out_glyph->X0 = (f32)(ink.x0 - (i32)pad) * inv;
                out_glyph->Y0 = (f32)(ink.y0 - (i32)baseline) * inv + IM_ROUND(baked->Ascent);
                out_glyph->X1 = out_glyph->X0 + (f32)gw * inv;
                out_glyph->Y1 = out_glyph->Y0 + (f32)gh * inv;
                out_glyph->Visible = true;
                out_glyph->Colored = ink.colored;
                out_glyph->PackId = pack_id;
                ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out_glyph, r, buf.Data,
                                                   ink.colored ? ImTextureFormat_RGBA32 : ImTextureFormat_Alpha8, gw * (i32)bpp);
            }
        }
    }
    lock->Release();
    return ok;
}

// ---- ImFontLoader ----------------------------------------------------------------------------------------

static bool src_init(ImFontAtlas*, ImFontConfig* src) {
    SrcData* sd = IM_NEW(SrcData)();
    sd->weight = src->FontLoaderFlags ? src->FontLoaderFlags : 400;
    sd->em_per_height = 0.0f;
    const ImFontConfig* main = src->DstFont && src->DstFont->Sources.Size ? src->DstFont->Sources[0] : nullptr;
    if (main && main->FontData && main->FontDataSize > 0)
        sd->em_per_height = ttf_em_per_height(main->FontData, (u32)main->FontDataSize, main->FontNo);
    if (sd->em_per_height <= 0.0f) sd->em_per_height = 0.82f;      // typical UI font: ascent + descent ≈ 1.2 em
    src->FontLoaderData = sd;
    return true;
}

static void src_destroy(ImFontAtlas*, ImFontConfig* src) {
    IM_DELETE((SrcData*)src->FontLoaderData);
    src->FontLoaderData = nullptr;
}

// The "glyph index" is the code point itself: the font is only chosen when the glyph is rasterized. Controls,
// surrogates, private use (the icon fonts' range) and noncharacters are left to ImGui's fallback glyph.
static int src_glyph_index(ImFontAtlas*, ImFontConfig*, ImWchar c) {
    const u32 cp = (u32)c;
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || (cp >= 0xD800 && cp <= 0xF8FF) || cp >= 0xF0000 || (cp & 0xFFFE) == 0xFFFE ||
        (cp >= 0xFDD0 && cp <= 0xFDEF))
        return 0;
    return (int)cp;
}

static bool src_contains(ImFontAtlas*, ImFontConfig*, int glyph_index) { return glyph_index > 0; }

static bool baked_load_glyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void*, int glyph_index,
                             ImFontGlyph* out_glyph, float* out_advance_x) {
    return rasterize(atlas, src, baked, (u32)glyph_index, out_glyph, out_advance_x);
}

static const ImFontLoader* loader() {
    static ImFontLoader l;
    if (!l.Name) {
        l.Name = "DirectWrite fallback";
        l.FontSrcInit = src_init;
        l.FontSrcDestroy = src_destroy;
        l.FontSrcGetGlyphIndexFromCodepoint = src_glyph_index;
        l.FontSrcContainsGlyph = src_contains;
        l.FontBakedLoadGlyph = baked_load_glyph;
    }
    return &l;
}

void font_dwrite_add_fallback(u32 weight) {
    ImFontConfig cfg;
    cfg.MergeMode = true;
    cfg.PixelSnapH = true;
    cfg.FontLoader = loader();
    cfg.FontLoaderFlags = weight;
    strcpy_s(cfg.Name, "DirectWrite fallback");
    ImGui::GetIO().Fonts->AddFont(&cfg);
}
