// Off-screen rendering: view geometry for CEF (get_view_rect / get_screen_info / get_screen_point) and frames into
// D3D11 textures the panel draws. Shared textures (on_accelerated_paint) are copied into our own texture inside
// the callback (CEF reuses them right after); the software path (on_paint) uploads the BGRA buffer.
#include "app/cef_internal.h"
#include "app/app.h"
#include "include/capi/cef_render_handler_capi.h"
#include <windows.h>
#include <d3d11_1.h>

namespace {
struct RenderHandler { cef_render_handler_t cef; CefRefCount rc; };
}  // namespace

static RenderHandler s_render;
static f32 s_view_x, s_view_y;                      // client pixels
static int s_dip_w = 800, s_dip_h = 600;
static f32 s_scale = 1.0f;
static bool s_shared_failed;                        // OpenSharedResource1 failed once (logged in the panel)

f32 cef_view_scale() { return s_scale; }
void cef_view_origin(f32* x, f32* y) { *x = s_view_x; *y = s_view_y; }
void cef_view_dip(int* w, int* h) { *w = s_dip_w; *h = s_dip_h; }

void browser_view_size(u32* w, u32* h) {
    *w = (u32)s_dip_w;
    *h = (u32)s_dip_h;
}

void cef_view_set(f32 x_px, f32 y_px, u32 w_px, u32 h_px) {
    s_view_x = x_px;
    s_view_y = y_px;
    const f32 scale = app_dpi_scale() > 0.25f ? app_dpi_scale() : 1.0f;
    int w = (int)(w_px / scale), h = (int)(h_px / scale);
    if (w < 16) w = 16;
    if (h < 16) h = 16;
    const bool scale_changed = scale != s_scale;
    if (w == s_dip_w && h == s_dip_h && !scale_changed) return;
    s_dip_w = w;
    s_dip_h = h;
    s_scale = scale;
    for (CefTab& t : g_cef_tabs) {
        if (!t.id || t.closing || !t.host) continue;
        if (scale_changed) t.host->notify_screen_info_changed(t.host);
        t.host->was_resized(t.host);
    }
}

void cef_tex_release(CefTex* t) {
    if (t->srv) t->srv->Release();
    if (t->tex) t->tex->Release();
    *t = {};
}

static bool tex_ensure(CefTex* t, u32 w, u32 h, DXGI_FORMAT fmt) {
    if (t->tex && t->w == w && t->h == h && t->format == (u32)fmt) return true;
    cef_tex_release(t);
    ID3D11Device* dev = (ID3D11Device*)app_d3d_device();
    if (!dev || !w || !h || w > 16384 || h > 16384) return false;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = fmt;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &t->tex))) return false;
    if (FAILED(dev->CreateShaderResourceView(t->tex, nullptr, &t->srv))) {
        cef_tex_release(t);
        return false;
    }
    t->w = w;
    t->h = h;
    t->format = (u32)fmt;
    return true;
}

static CefTab* tab_of(cef_browser_t* b) {
    CefTab* t = cef_tab_by_browser(b);
    cef_release(b);
    return t;
}

// ---- cef_render_handler_t ---------------------------------------------------------------------------------

static void CEF_CALLBACK get_view_rect(cef_render_handler_t*, cef_browser_t* b, cef_rect_t* r) {
    cef_release(b);
    *r = { 0, 0, s_dip_w, s_dip_h };
}

static int CEF_CALLBACK get_screen_info(cef_render_handler_t*, cef_browser_t* b, cef_screen_info_t* si) {
    cef_release(b);
    si->device_scale_factor = s_scale;
    si->depth = 24;
    si->depth_per_component = 8;
    si->rect = { 0, 0, s_dip_w, s_dip_h };
    si->available_rect = si->rect;
    return 1;
}

static int CEF_CALLBACK get_screen_point(cef_render_handler_t*, cef_browser_t* b, int vx, int vy, int* sx, int* sy) {
    cef_release(b);
    POINT p = { (LONG)(s_view_x + vx * s_scale), (LONG)(s_view_y + vy * s_scale) };
    if (!ClientToScreen((HWND)app_hwnd(), &p)) return 0;
    *sx = p.x;
    *sy = p.y;
    return 1;
}

static void CEF_CALLBACK on_popup_show(cef_render_handler_t*, cef_browser_t* b, int show) {
    CefTab* t = tab_of(b);
    if (!t) return;
    t->popup_shown = show != 0;
    if (!show) cef_tex_release(&t->popup);
    app_wake();
}

static void CEF_CALLBACK on_popup_size(cef_render_handler_t*, cef_browser_t* b, const cef_rect_t* r) {
    CefTab* t = tab_of(b);
    if (t) t->popup_rect = *r;
}

static void CEF_CALLBACK on_paint(cef_render_handler_t*, cef_browser_t* b, cef_paint_element_type_t type, size_t ndirty,
                                  const cef_rect_t* dirty, const void* buffer, int w, int h) {
    CefTab* t = tab_of(b);
    if (!t || !buffer || w <= 0 || h <= 0) return;
    CefTex* tex = type == PET_POPUP ? &t->popup : &t->view;
    const bool fresh = !tex->tex || tex->w != (u32)w || tex->h != (u32)h;
    if (!tex_ensure(tex, (u32)w, (u32)h, DXGI_FORMAT_B8G8R8A8_UNORM)) return;
    ID3D11DeviceContext* ctx = (ID3D11DeviceContext*)app_d3d_context();
    // Upload the union of the dirty rects (the whole frame for a new texture).
    int x0 = 0, y0 = 0, x1 = w, y1 = h;
    if (!fresh && ndirty) {
        x0 = w; y0 = h; x1 = 0; y1 = 0;
        for (size_t i = 0; i < ndirty; ++i) {
            const cef_rect_t& r = dirty[i];
            if (r.x < x0) x0 = r.x;
            if (r.y < y0) y0 = r.y;
            if (r.x + r.width > x1) x1 = r.x + r.width;
            if (r.y + r.height > y1) y1 = r.y + r.height;
        }
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        if (x1 <= x0 || y1 <= y0) return;
    }
    const D3D11_BOX box = { (UINT)x0, (UINT)y0, 0, (UINT)x1, (UINT)y1, 1 };
    const u8* src = (const u8*)buffer + ((size_t)y0 * (size_t)w + (size_t)x0) * 4;
    ctx->UpdateSubresource(tex->tex, 0, &box, src, (UINT)w * 4, 0);
    app_wake();
}

u32 g_cef_paints, g_cef_paint_px;

static void CEF_CALLBACK on_accelerated_paint(cef_render_handler_t*, cef_browser_t* b, cef_paint_element_type_t type, size_t ndirty,
                                              const cef_rect_t* dirty, const cef_accelerated_paint_info_t* info) {
    ++g_cef_paints;
    for (size_t i = 0; i < ndirty; ++i) g_cef_paint_px += (u32)(dirty[i].width * dirty[i].height);
    CefTab* t = tab_of(b);
    if (!t || !info || !info->shared_texture_handle) return;
    ID3D11Device* dev = (ID3D11Device*)app_d3d_device();
    ID3D11DeviceContext* ctx = (ID3D11DeviceContext*)app_d3d_context();
    ID3D11Device1* dev1 = nullptr;
    if (!dev || FAILED(dev->QueryInterface(__uuidof(ID3D11Device1), (void**)&dev1))) return;
    ID3D11Texture2D* src = nullptr;
    const HRESULT hr = dev1->OpenSharedResource1(info->shared_texture_handle, __uuidof(ID3D11Texture2D), (void**)&src);
    dev1->Release();
    if (FAILED(hr) || !src) {
        s_shared_failed = true;
        return;
    }
    D3D11_TEXTURE2D_DESC d;
    src->GetDesc(&d);
    CefTex* tex = type == PET_POPUP ? &t->popup : &t->view;
    t->accelerated = true;
    if (tex_ensure(tex, d.Width, d.Height, d.Format)) {
        ctx->CopyResource(tex->tex, src);
        ctx->Flush();
    }
    src->Release();
    app_wake();
}

bool cef_shared_texture_failed() { return s_shared_failed; }

cef_render_handler_t* cef_render_handler() {
    if (!s_render.cef.base.size) {
        cef_ref_init(&s_render);
        s_render.cef.get_view_rect = get_view_rect;
        s_render.cef.get_screen_info = get_screen_info;
        s_render.cef.get_screen_point = get_screen_point;
        s_render.cef.on_popup_show = on_popup_show;
        s_render.cef.on_popup_size = on_popup_size;
        s_render.cef.on_paint = on_paint;
        s_render.cef.on_accelerated_paint = on_accelerated_paint;
    }
    return &s_render.cef;
}
