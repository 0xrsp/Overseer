// Pop-out native Win32 OS window hosting multi-tab text / markdown editing (app/editor_window.h).
// Shares main_gui.cpp's D3D11 device and ImFontAtlas; owns its own HWND, DXGI swapchain, and secondary ImGuiContext.
#include "app/editor_window.h"
#include "app/app.h"
#include "app/editor_view.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "agent/fsutil.h"
#include "project/paths.h"
#include "ce/editor_files.h"
#include "zc/capture.h"
#include "zc/placement.h"
#include "zc/shellopen.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "zc/win_style.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
constexpr u32 ED_MAX_TABS = 32;
constexpr f64 ED_POLL_INTERVAL = 1.5;
static const wchar_t* const ED_WND_CLASS = L"multi-acc-ade-editor";
static const char* const ED_CONFIRM_POPUP = "Unsaved changes###ed_unsaved";

struct EditorWin {
    HWND hwnd;
    bool class_reg;
    IDXGISwapChain* swapchain;
    ID3D11RenderTargetView* rtv;
    u32 resize_w, resize_h;
    bool occluded;
    ImGuiContext* imgui_ctx;
    f32 dpi;
    f32 applied_font_size;
    bool style_dirty;
    WindowIcons icons;

    EditorTab* tabs[ED_MAX_TABS];
    u32 tab_count;
    i32 active;                     // active tab index, -1 = none
    i32 select_tab;                 // >= 0: programmatically select this tab on the next frame

    i32 confirm_close_tab;          // >= 0: dirty tab awaiting close confirmation
    bool confirm_close_win;         // true: whole window awaiting close confirmation
    bool open_confirm_popup;
    bool pending_destroy;
    bool in_render;

    f64 next_poll_t;
    bool poll_now;
    char last_win_title[320];

    // Present vsync pacing when main window is occluded / minimized
    f64 last_present_t;
    u32 fast_streak;
    bool must_pace;
};
}  // namespace

static EditorWin s_ed = {
    nullptr, false, nullptr, nullptr, 0, 0, false, nullptr, 1.0f, 0.0f, false, {},
    {}, 0, -1, -1, -1, false, false, false, false, 0.0, false, {}, 0.0, 0, false
};

// ---- helpers -----------------------------------------------------------------------------------------------

static bool paths_same(const char* a, const char* b) {
    for (;; ++a, ++b) {
        char x = *a == '/' ? '\\' : *a;
        char y = *b == '/' ? '\\' : *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return false;
        if (!x) return true;
    }
}

static const char* path_basename(const char* path) {
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

static bool normalize_path(const char* in, char* out, u32 cap) {
    if (!in || !in[0]) return false;
    wchar_t w[PATH_CAP + 16];
    if (!wide_from_utf8(w, ARRAY_COUNT(w), in)) return false;
    wchar_t full[PATH_CAP + 16];
    const DWORD n = GetFullPathNameW(w, ARRAY_COUNT(full), full, nullptr);
    if (!n || n >= ARRAY_COUNT(full)) return false;
    return utf8_from_wide(out, cap, full) > 0;
}

static void apply_ed_title_bar() {
    if (!s_ed.hwnd) return;
    f32 bg[3], fg[3];
    theme_bg_rgb(bg);
    theme_text_rgb(fg);
    style_title_bar(s_ed.hwnd, theme_is_dark(), bg, fg);
}

static void apply_ed_style() {
    f32 fs = g_config.font_size;
    if (!(fs >= 8.0f && fs <= 32.0f)) fs = CONFIG_FONT_SIZE_DEFAULT;
    const f32 dpi = s_ed.dpi > 0.0f ? s_ed.dpi : 1.0f;
    theme_apply_context_style(dpi, fs);
    // Main context's hover-light-up and overlay-scrollbar context hooks don't run on this secondary context; give
    // tabs, menus, and preview / popup scrollbars clean Material styling directly.
    ImGuiStyle& st = ImGui::GetStyle();
    const f32 scale = dpi * theme_zoom();
    st.ScrollbarSize = floorf(8.0f * scale + 0.5f);
    st.Colors[ImGuiCol_HeaderHovered] = theme_hover(g_pal.container);
    st.Colors[ImGuiCol_HeaderActive] = theme_pressed(g_pal.container);
    st.Colors[ImGuiCol_TabHovered] = theme_hover(g_pal.container);
    s_ed.applied_font_size = fs;
    s_ed.style_dirty = false;
}

static void update_window_title() {
    if (!s_ed.hwnd) return;
    char title[320];
    if (s_ed.active >= 0 && (u32)s_ed.active < s_ed.tab_count && s_ed.tabs[s_ed.active]) {
        const EditorTab* t = s_ed.tabs[s_ed.active];
        snprintf(title, sizeof(title), "%s%s \xE2\x80\x94 Overseer Editor",
                 t->title[0] ? t->title : "Untitled",
                 text_buf_dirty(&t->buf) ? " *" : "");
    } else {
        str_copy(title, sizeof(title), "Overseer Editor");
    }
    if (!strcmp(title, s_ed.last_win_title)) return;
    str_copy(s_ed.last_win_title, sizeof(s_ed.last_win_title), title);
    wchar_t w[320];
    wide_from_utf8_trunc(w, ARRAY_COUNT(w), title);
    SetWindowTextW(s_ed.hwnd, w);
}

static void save_ed_placement() {
    if (!s_ed.hwnd) return;
    WinPlacement wp = {};
    if (!save_placement(s_ed.hwnd, &wp) || !wp.valid) return;
    g_config.ed_has_placement = true;
    g_config.ed_x = wp.x;
    g_config.ed_y = wp.y;
    g_config.ed_w = wp.w;
    g_config.ed_h = wp.h;
    g_config.ed_maximized = wp.maximized;
    state_config_changed();
}

// ---- D3D11 swapchain ---------------------------------------------------------------------------------------

static void ed_release_rtv() {
    if (s_ed.rtv) {
        s_ed.rtv->Release();
        s_ed.rtv = nullptr;
    }
}

static bool ed_create_rtv() {
    ID3D11Device* dev = (ID3D11Device*)app_d3d_device();
    if (!dev || !s_ed.swapchain) return false;
    ID3D11Texture2D* back = nullptr;
    if (FAILED(s_ed.swapchain->GetBuffer(0, IID_PPV_ARGS(&back))) || !back) return false;
    const HRESULT hr = dev->CreateRenderTargetView(back, nullptr, &s_ed.rtv);
    back->Release();
    if (FAILED(hr)) s_ed.rtv = nullptr;
    return s_ed.rtv != nullptr;
}

static bool ed_create_swapchain() {
    ID3D11Device* dev = (ID3D11Device*)app_d3d_device();
    if (!dev || !s_ed.hwnd) return false;
    IDXGIDevice* dxgi_dev = nullptr;
    if (FAILED(dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi_dev)) || !dxgi_dev) return false;
    IDXGIAdapter* adapter = nullptr;
    HRESULT hr = dxgi_dev->GetAdapter(&adapter);
    dxgi_dev->Release();
    if (FAILED(hr) || !adapter) return false;
    IDXGIFactory* factory = nullptr;
    hr = adapter->GetParent(__uuidof(IDXGIFactory), (void**)&factory);
    adapter->Release();
    if (FAILED(hr) || !factory) return false;

    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = s_ed.hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    hr = factory->CreateSwapChain(dev, &sd, &s_ed.swapchain);
    if (SUCCEEDED(hr)) factory->MakeWindowAssociation(s_ed.hwnd, DXGI_MWA_NO_ALT_ENTER);
    factory->Release();
    if (FAILED(hr) || !s_ed.swapchain) {
        s_ed.swapchain = nullptr;
        return false;
    }
    return ed_create_rtv();
}

static void ed_apply_resize() {
    if (!s_ed.resize_w || !s_ed.resize_h || !s_ed.swapchain) return;
    ed_release_rtv();
    s_ed.swapchain->ResizeBuffers(0, s_ed.resize_w, s_ed.resize_h, DXGI_FORMAT_UNKNOWN, 0);
    s_ed.resize_w = s_ed.resize_h = 0;
    ed_create_rtv();
}

// ---- lifecycle ---------------------------------------------------------------------------------------------

static void free_all_tabs() {
    for (u32 i = 0; i < s_ed.tab_count; ++i) {
        if (s_ed.tabs[i]) {
            editor_tab_free(s_ed.tabs[i]);
            free(s_ed.tabs[i]);
            s_ed.tabs[i] = nullptr;
        }
    }
    s_ed.tab_count = 0;
    s_ed.active = -1;
    s_ed.select_tab = -1;
    s_ed.confirm_close_tab = -1;
    s_ed.confirm_close_win = false;
    s_ed.open_confirm_popup = false;
}

static void destroy_editor_window() {
    save_ed_placement();
    free_all_tabs();
    if (s_ed.imgui_ctx) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(s_ed.imgui_ctx);
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext(s_ed.imgui_ctx);
        s_ed.imgui_ctx = nullptr;
        ImGui::SetCurrentContext(prev);
    }
    ed_release_rtv();
    if (s_ed.swapchain) {
        s_ed.swapchain->Release();
        s_ed.swapchain = nullptr;
    }
    if (s_ed.hwnd) {
        HWND h = s_ed.hwnd;
        s_ed.hwnd = nullptr;
        DestroyWindow(h);
    }
    window_icons_free(&s_ed.icons);
    s_ed.resize_w = s_ed.resize_h = 0;
    s_ed.occluded = false;
    s_ed.pending_destroy = false;
    s_ed.last_win_title[0] = 0;
    s_ed.fast_streak = 0;
    s_ed.must_pace = false;
}

static LRESULT WINAPI ed_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (s_ed.imgui_ctx) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(s_ed.imgui_ctx);
        if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) win_wheel_mouse_pos(hwnd, msg, lp);
        else if (msg == WM_SETFOCUS) win_focus_mouse_pos(hwnd);
        else if (msg == WM_KILLFOCUS) win_clear_imgui_input();
        const LRESULT handled = ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp);
        ImGui::SetCurrentContext(prev);
        if (handled) {
            app_wake();
            return 1;
        }
    }
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) {
                s_ed.resize_w = LOWORD(lp);
                s_ed.resize_h = HIWORD(lp);
            }
            app_wake();
            return 0;
        case WM_DPICHANGED:
            s_ed.dpi = win_dpi_changed(hwnd, wp, lp, s_ed.dpi, DPI_TRUST_PARAMS);
            update_window_icons(hwnd, &s_ed.icons, app_module(), L"ADE_ICON");
            s_ed.style_dirty = true;
            app_wake();
            return 0;
        case WM_SETFOCUS:
            s_ed.poll_now = true;
            app_wake();
            return 0;
        case WM_SYSCOMMAND:
            if (win_suppress_keymenu(wp, lp, true)) return 0;
            break;
        case WM_GETMINMAXINFO:
            win_min_track_size(lp, 480, 320, s_ed.dpi > 0.0f ? s_ed.dpi : 1.0f);
            return 0;
        case WM_CLOSE:
            if (editor_has_unsaved()) {
                s_ed.confirm_close_win = true;
                s_ed.confirm_close_tab = -1;
                s_ed.open_confirm_popup = true;
                if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (!s_ed.in_render) {
                destroy_editor_window();
            } else {
                s_ed.pending_destroy = true;
            }
            app_wake();
            return 0;
    }
    if (is_user_input(msg, true)) app_wake();
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool ensure_window() {
    if (s_ed.hwnd) return true;
    ID3D11Device* dev = (ID3D11Device*)app_d3d_device();
    ID3D11DeviceContext* d3d_ctx = (ID3D11DeviceContext*)app_d3d_context();
    ImGuiContext* prev = ImGui::GetCurrentContext();
    if (!dev || !d3d_ctx || !prev) return false;

    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!s_ed.class_reg) {
        f32 bg[3];
        theme_bg_rgb(bg);
        HMODULE res = (HMODULE)app_module();
        HICON icon = (HICON)LoadImageW(res, L"ADE_ICON", IMAGE_ICON,
                                       GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
        HICON icon_sm = (HICON)LoadImageW(res, L"ADE_ICON", IMAGE_ICON,
                                          GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
        WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, ed_wnd_proc, 0, 0, inst, icon, LoadCursorW(nullptr, IDC_ARROW),
                           CreateSolidBrush((COLORREF)to_colorref(bg)), nullptr, ED_WND_CLASS, icon_sm };
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        s_ed.class_reg = true;
    }

    const WinPlacement saved = { g_config.ed_has_placement, g_config.ed_x, g_config.ed_y,
                                 g_config.ed_w, g_config.ed_h, g_config.ed_maximized };
    PlacementOptions opt = {};
    opt.default_w = 1100;
    opt.default_h = 760;
    const f32 mon_dpi = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
    WinRect r = {};
    bool maximized = false;
    const bool use_saved = initial_rect(&saved, &opt, mon_dpi, &r, &maximized);

    s_ed.hwnd = CreateWindowW(ED_WND_CLASS, L"Overseer Editor", WS_OVERLAPPEDWINDOW,
                              r.left, r.top, r.right - r.left, r.bottom - r.top,
                              nullptr, nullptr, inst, nullptr);
    if (!s_ed.hwnd) return false;

    update_window_icons(s_ed.hwnd, &s_ed.icons, app_module(), L"ADE_ICON");
    apply_ed_title_bar();
    f32 bg[3];
    theme_bg_rgb(bg);
    set_class_background(s_ed.hwnd, bg);

    if (!ed_create_swapchain()) {
        destroy_editor_window();
        return false;
    }

    s_ed.dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(s_ed.hwnd);
    if (!(s_ed.dpi > 0.0f)) s_ed.dpi = 1.0f;

    ImFontAtlas* shared_atlas = ImGui::GetIO().Fonts;
    s_ed.imgui_ctx = ImGui::CreateContext(shared_atlas);
    ImGui::SetCurrentContext(s_ed.imgui_ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui_ImplWin32_Init(s_ed.hwnd);
    ImGui_ImplDX11_Init(dev, d3d_ctx);
    if (g_fonts.regular) io.FontDefault = g_fonts.regular;
    apply_ed_style();
    ImGui::SetCurrentContext(prev);

    placement_show(s_ed.hwnd, use_saved ? &r : nullptr, maximized,
                   g_args.scripted ? PLACEMENT_SHOW_NOACTIVATE : PLACEMENT_SHOW_NORMAL);
    return true;
}

// ---- file I/O & tab management -----------------------------------------------------------------------------

static bool save_tab(EditorTab* t) {
    if (!t) return false;
    Vec<char> out = {};
    if (!text_buf_serialize(&t->buf, &out)) {
        editor_tab_set_toast(t, "Save failed: out of memory", 4.0);
        return false;
    }
    char err[256];
    const bool ok = fs_write_atomic(t->path, out.data ? out.data : "", out.count, err, sizeof(err));
    vec_free(&out);
    if (!ok) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Save failed: %.100s", err);
        editor_tab_set_toast(t, msg, 4.0);
        return false;
    }
    FsStat st = {};
    if (fs_stat(t->path, &st) && st.exists) {
        t->disk_mtime = st.mtime;
        t->disk_size = st.size;
    }
    t->disk_conflict = false;
    text_buf_mark_saved(&t->buf);
    editor_tab_set_toast(t, "Saved");
    update_window_title();
    return true;
}

static bool reload_tab(EditorTab* t, bool from_disk_poll) {
    if (!t) return false;
    Vec<char> bytes = {};
    char err[256];
    if (!fs_read(t->path, &bytes, TEXT_BUF_MAX_BYTES, err, sizeof(err))) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Reload failed: %.100s", err);
        editor_tab_set_toast(t, msg, 4.0);
        vec_free(&bytes);
        return false;
    }
    u32 old_line = 0, old_col = 0;
    text_buf_pos_of(&t->buf, t->buf.cursor, &old_line, &old_col);
    const f32 old_sy = t->canvas.scroll_y;
    const f32 old_sx = t->canvas.scroll_x;
    if (!text_buf_load(&t->buf, bytes.data ? bytes.data : "", bytes.count)) {
        vec_free(&bytes);
        editor_tab_set_toast(t, "Reload failed: out of memory", 4.0);
        return false;
    }
    vec_free(&bytes);
    code_canvas_reset_caches(&t->canvas);
    const u32 nlines = text_buf_line_count(&t->buf);
    const u32 cl = old_line < nlines ? old_line : (nlines ? nlines - 1 : 0);
    const u32 off = text_buf_offset_of(&t->buf, cl, old_col);
    text_buf_set_cursor(&t->buf, off, false);
    t->canvas.scroll_y = old_sy;
    t->canvas.scroll_x = old_sx;
    FsStat st = {};
    if (fs_stat(t->path, &st) && st.exists) {
        t->disk_mtime = st.mtime;
        t->disk_size = st.size;
    }
    t->disk_conflict = false;
    editor_tab_set_toast(t, from_disk_poll ? "Reloaded from disk" : "Reloaded");
    update_window_title();
    return true;
}

static void poll_disk_changes() {
    if (s_ed.active < 0 || (u32)s_ed.active >= s_ed.tab_count) return;
    const f64 now = timer_now();
    if (!s_ed.poll_now && now < s_ed.next_poll_t) return;
    s_ed.poll_now = false;
    s_ed.next_poll_t = now + ED_POLL_INTERVAL;

    EditorTab* t = s_ed.tabs[s_ed.active];
    if (!t) return;
    FsStat st = {};
    if (!fs_stat(t->path, &st) || !st.exists) return;
    if (st.mtime != t->disk_mtime || st.size != t->disk_size) {
        if (!text_buf_dirty(&t->buf)) reload_tab(t, true);
        else t->disk_conflict = true;
    }
}

static void close_tab_now(i32 idx) {
    if (idx < 0 || (u32)idx >= s_ed.tab_count) return;
    EditorTab* t = s_ed.tabs[idx];
    if (t) {
        editor_tab_free(t);
        free(t);
    }
    if ((u32)idx + 1 < s_ed.tab_count)
        memmove(&s_ed.tabs[idx], &s_ed.tabs[idx + 1], (s_ed.tab_count - (u32)idx - 1) * sizeof(EditorTab*));
    --s_ed.tab_count;
    s_ed.tabs[s_ed.tab_count] = nullptr;

    if (s_ed.confirm_close_tab == idx) s_ed.confirm_close_tab = -1;
    else if (s_ed.confirm_close_tab > idx) --s_ed.confirm_close_tab;

    if (s_ed.tab_count == 0) {
        s_ed.active = -1;
        s_ed.select_tab = -1;
        s_ed.pending_destroy = true;
    } else {
        if (s_ed.active > idx) --s_ed.active;
        if (s_ed.active >= (i32)s_ed.tab_count) s_ed.active = (i32)s_ed.tab_count - 1;
        if (s_ed.active < 0) s_ed.active = 0;
        s_ed.select_tab = s_ed.active;
    }
    update_window_title();
}

static void request_close_tab(i32 idx, bool force) {
    if (idx < 0 || (u32)idx >= s_ed.tab_count || !s_ed.tabs[idx]) return;
    if (!force && text_buf_dirty(&s_ed.tabs[idx]->buf)) {
        s_ed.confirm_close_tab = idx;
        s_ed.confirm_close_win = false;
        s_ed.open_confirm_popup = true;
    } else {
        close_tab_now(idx);
    }
}

// ---- UI drawing --------------------------------------------------------------------------------------------

static void draw_confirm_modal() {
    if (s_ed.open_confirm_popup) {
        ImGui::OpenPopup(ED_CONFIRM_POPUP);
        s_ed.open_confirm_popup = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 25.0f, 0.0f));
    if (!ImGui::BeginPopupModal(ED_CONFIRM_POPUP, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize))
        return;

    if (s_ed.confirm_close_win) {
        u32 dirty_n = 0;
        for (u32 i = 0; i < s_ed.tab_count; ++i)
            if (s_ed.tabs[i] && text_buf_dirty(&s_ed.tabs[i]->buf)) ++dirty_n;

        if (dirty_n == 0) {
            s_ed.confirm_close_win = false;
            s_ed.pending_destroy = true;
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        char msg[128];
        if (dirty_n == 1) snprintf(msg, sizeof(msg), "You have 1 unsaved file. Save changes before closing?");
        else snprintf(msg, sizeof(msg), "You have %u unsaved files. Save changes before closing?", dirty_n);
        ImGui::TextWrapped("%s", msg);
        ImGui::Spacing();
        u32 shown = 0;
        for (u32 i = 0; i < s_ed.tab_count && shown < 6; ++i) {
            if (s_ed.tabs[i] && text_buf_dirty(&s_ed.tabs[i]->buf)) {
                ImGui::TextDisabled("  \xE2\x80\xA2  %s", s_ed.tabs[i]->title);
                ++shown;
            }
        }
        if (dirty_n > shown) ImGui::TextDisabled("  \xE2\x80\xA6 and %u more", dirty_n - shown);
        ImGui::Spacing();
        if (ui_button(dirty_n == 1 ? "Save" : "Save All", UI_BTN_FILLED)) {
            bool all_ok = true;
            for (u32 i = 0; i < s_ed.tab_count; ++i)
                if (s_ed.tabs[i] && text_buf_dirty(&s_ed.tabs[i]->buf) && !save_tab(s_ed.tabs[i])) all_ok = false;
            s_ed.confirm_close_win = false;
            if (all_ok) s_ed.pending_destroy = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ui_button("Don't Save", UI_BTN_DANGER)) {
            s_ed.confirm_close_win = false;
            s_ed.pending_destroy = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            s_ed.confirm_close_win = false;
            ImGui::CloseCurrentPopup();
        }
    } else if (s_ed.confirm_close_tab >= 0 && (u32)s_ed.confirm_close_tab < s_ed.tab_count &&
               s_ed.tabs[s_ed.confirm_close_tab]) {
        EditorTab* t = s_ed.tabs[s_ed.confirm_close_tab];
        ImGui::TextWrapped("Save changes to \"%s\" before closing?", t->title[0] ? t->title : "Untitled");
        ui_hint("Your changes will be lost if you don't save them.");
        ImGui::Spacing();
        if (ui_button("Save", UI_BTN_FILLED)) {
            const i32 idx = s_ed.confirm_close_tab;
            s_ed.confirm_close_tab = -1;
            if (save_tab(t)) close_tab_now(idx);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ui_button("Don't Save", UI_BTN_DANGER)) {
            const i32 idx = s_ed.confirm_close_tab;
            s_ed.confirm_close_tab = -1;
            close_tab_now(idx);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            s_ed.confirm_close_tab = -1;
            ImGui::CloseCurrentPopup();
        }
    } else {
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

static void draw_editor_ui() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const ImGuiWindowFlags root_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                        ImGuiWindowFlags_NoScrollWithMouse;
    if (ImGui::Begin("##ed_root", nullptr, root_flags)) {
        const f32 scale = (s_ed.dpi > 0.0f ? s_ed.dpi : 1.0f) * theme_zoom();
        const f32 pad_x = floorf(8.0f * scale + 0.5f);
        const f32 pad_y = floorf(5.0f * scale + 0.5f);
        const f32 strip_h = ImGui::GetFrameHeight() + pad_y * 2.0f;
        const ImVec2 win_pos = ImGui::GetWindowPos();
        const ImVec2 win_sz = ImGui::GetWindowSize();

        i32 close_idx = -1;

        ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.page);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad_x, pad_y));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
        if (ImGui::BeginChild("##ed_tabstrip", ImVec2(win_sz.x, strip_h),
                              ImGuiChildFlags_AlwaysUseWindowPadding,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            const ImGuiTabBarFlags tb_flags = ImGuiTabBarFlags_AutoSelectNewTabs |
                                              ImGuiTabBarFlags_Reorderable |
                                              ImGuiTabBarFlags_FittingPolicyScroll;
            if (ImGui::BeginTabBar("##ed_tabs", tb_flags)) {
                for (u32 i = 0; i < s_ed.tab_count; ++i) {
                    EditorTab* t = s_ed.tabs[i];
                    if (!t) continue;
                    ImGui::PushID((void*)t);
                    bool keep_open = true;
                    ImGuiTabItemFlags tf = 0;
                    if (text_buf_dirty(&t->buf)) tf |= ImGuiTabItemFlags_UnsavedDocument;
                    if (s_ed.select_tab == (i32)i) tf |= ImGuiTabItemFlags_SetSelected;
                    char label[300];
                    snprintf(label, sizeof(label), "%s###ed_t", t->title[0] ? t->title : "Untitled");
                    const bool selected = ImGui::BeginTabItem(label, &keep_open, tf);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ui_tooltip("%s", t->path);
                    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) close_idx = (i32)i;
                    if (ImGui::BeginPopupContextItem("##ed_tab_ctx")) {
                        if (ImGui::MenuItem("Close")) close_idx = (i32)i;
                        if (ImGui::MenuItem("Copy Path")) ImGui::SetClipboardText(t->path);
                        if (ImGui::MenuItem("Show in Explorer")) {
                            char err[256];
                            shell_select_in_folder(t->path, err, sizeof(err));
                        }
                        if (ImGui::MenuItem("Open Externally")) ui_open_file_external(t->path);
                        ImGui::EndPopup();
                    }
                    if (selected) {
                        if (s_ed.active != (i32)i && s_ed.select_tab < 0) {
                            s_ed.active = (i32)i;
                            s_ed.poll_now = true;
                            update_window_title();
                        }
                        ImGui::EndTabItem();
                    }
                    if (!keep_open) close_idx = (i32)i;
                    ImGui::PopID();
                }
                s_ed.select_tab = -1;
                ImGui::EndTabBar();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor();

        ImGui::GetWindowDrawList()->AddLine(
            ImVec2(win_pos.x, win_pos.y + strip_h - 1.0f),
            ImVec2(win_pos.x + win_sz.x, win_pos.y + strip_h - 1.0f),
            ImGui::ColorConvertFloat4ToU32(g_pal.outline_variant), 1.0f);

        ImGui::SetCursorPos(ImVec2(0.0f, strip_h));
        if (s_ed.active >= 0 && (u32)s_ed.active < s_ed.tab_count && s_ed.tabs[s_ed.active]) {
            EditorTab* cur = s_ed.tabs[s_ed.active];
            EditorViewActions act = {};
            editor_view_draw(cur, g_config.editor_vim, &act);
            bool saved_ok = true;
            if (act.save) saved_ok = save_tab(cur);
            if (act.reload) reload_tab(cur, false);
            if (act.open_external) ui_open_file_external(cur->path);
            if (act.show_in_explorer) {
                char err[256];
                shell_select_in_folder(cur->path, err, sizeof(err));
            }
            if (act.vim_toggled) {
                g_config.editor_vim = !g_config.editor_vim;
                state_config_changed();
            }
            if (act.md_mode_changed) {
                g_config.editor_md_mode = cur->md_mode;
                state_config_changed();
            }
            if (act.wrap_toggled) {
                g_config.editor_word_wrap = cur->word_wrap;
                state_config_changed();
            }
            if (act.close_tab || act.force_close_tab) {
                if (act.force_close_tab || !act.save || saved_ok)
                    request_close_tab(s_ed.active, act.force_close_tab);
            } else if (act.next_tab && s_ed.tab_count > 1) {
                s_ed.active = (s_ed.active + 1) % (i32)s_ed.tab_count;
                s_ed.select_tab = s_ed.active;
                s_ed.poll_now = true;
            } else if (act.prev_tab && s_ed.tab_count > 1) {
                s_ed.active = (s_ed.active - 1 + (i32)s_ed.tab_count) % (i32)s_ed.tab_count;
                s_ed.select_tab = s_ed.active;
                s_ed.poll_now = true;
            }
            update_window_title();
        }

        if (close_idx >= 0) request_close_tab(close_idx, false);
        draw_confirm_modal();
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
}

// ---- public API --------------------------------------------------------------------------------------------

bool editor_open_file(const char* path, u32 line) {
    if (!path || !path[0] || !editor_supports_file(path)) return false;
    char norm[PATH_CAP];
    if (!normalize_path(path, norm, sizeof(norm))) return false;

    for (u32 i = 0; i < s_ed.tab_count; ++i) {
        if (s_ed.tabs[i] && paths_same(s_ed.tabs[i]->path, norm)) {
            s_ed.active = (i32)i;
            s_ed.select_tab = (i32)i;
            if (line > 0) editor_tab_goto_line(s_ed.tabs[i], line);
            s_ed.tabs[i]->focus_editor = true;
            s_ed.poll_now = true;
            update_window_title();
            if (s_ed.hwnd && !g_args.scripted) {
                if (IsIconic(s_ed.hwnd)) ShowWindow(s_ed.hwnd, SW_RESTORE);
                SetForegroundWindow(s_ed.hwnd);
            }
            app_wake();
            return true;
        }
    }

    if (s_ed.tab_count >= ED_MAX_TABS) return false;

    Vec<char> bytes = {};
    char err[256];
    if (!fs_read(norm, &bytes, TEXT_BUF_MAX_BYTES, err, sizeof(err))) {
        vec_free(&bytes);
        return false;
    }
    if (editor_looks_binary(bytes.data ? bytes.data : "", bytes.count)) {
        vec_free(&bytes);
        return false;
    }
    if (!ensure_window()) {
        vec_free(&bytes);
        return false;
    }

    EditorTab* t = (EditorTab*)calloc(1, sizeof(EditorTab));
    if (!t) {
        vec_free(&bytes);
        return false;
    }
    editor_tab_init(t);
    str_copy(t->path, sizeof(t->path), norm);
    str_copy(t->title, sizeof(t->title), path_basename(norm));
    t->is_markdown = editor_is_markdown(norm);
    t->hl_lang = editor_lang_for_path(norm);
    t->md_mode = t->is_markdown
                     ? (g_config.editor_md_mode <= ED_MD_SPLIT ? g_config.editor_md_mode : (u8)ED_MD_SPLIT)
                     : (u8)ED_MD_RAW;
    t->word_wrap = g_config.editor_word_wrap;
    t->buf.tab_width = editor_indent_width(t->hl_lang, t->is_markdown);
    t->buf.hl_lang = t->hl_lang;

    if (!text_buf_load(&t->buf, bytes.data ? bytes.data : "", bytes.count)) {
        editor_tab_free(t);
        free(t);
        vec_free(&bytes);
        return false;
    }
    vec_free(&bytes);

    FsStat st = {};
    if (fs_stat(norm, &st) && st.exists) {
        t->disk_mtime = st.mtime;
        t->disk_size = st.size;
    }
    if (line > 0) editor_tab_goto_line(t, line);
    t->focus_editor = true;

    s_ed.tabs[s_ed.tab_count++] = t;
    s_ed.active = (i32)(s_ed.tab_count - 1);
    s_ed.select_tab = s_ed.active;
    s_ed.next_poll_t = timer_now() + ED_POLL_INTERVAL;
    update_window_title();

    if (s_ed.hwnd && !g_args.scripted) {
        if (IsIconic(s_ed.hwnd)) ShowWindow(s_ed.hwnd, SW_RESTORE);
        SetForegroundWindow(s_ed.hwnd);
    }
    app_wake();
    return true;
}

bool editor_window_open() { return s_ed.hwnd != nullptr; }

bool editor_window_visible() {
    if (!s_ed.hwnd || !IsWindowVisible(s_ed.hwnd) || IsIconic(s_ed.hwnd)) return false;
    if (s_ed.occluded && s_ed.swapchain &&
        s_ed.swapchain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
        return false;
    return true;
}

void editor_window_render() {
    if (!s_ed.hwnd || !s_ed.imgui_ctx || !s_ed.swapchain) return;
    if (s_ed.pending_destroy) {
        destroy_editor_window();
        return;
    }
    if (!IsWindowVisible(s_ed.hwnd) || IsIconic(s_ed.hwnd)) return;

    ImGuiContext* prev = ImGui::GetCurrentContext();
    // Shared ImFontAtlas requires its owning (main) context to have executed at least one NewFrame first.
    if (prev && ImGui::GetFrameCount() == 0) return;

    s_ed.occluded = false;
    poll_disk_changes();
    ed_apply_resize();
    if (!s_ed.rtv) return;

    ImGui::SetCurrentContext(s_ed.imgui_ctx);
    s_ed.in_render = true;

    f32 want_fs = g_config.font_size;
    if (!(want_fs >= 8.0f && want_fs <= 32.0f)) want_fs = CONFIG_FONT_SIZE_DEFAULT;
    if (s_ed.style_dirty || want_fs != s_ed.applied_font_size) {
        apply_ed_style();
        apply_ed_title_bar();
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    if (!g_args.scripted) sync_modifier_keys();
    ImGui::NewFrame();
    draw_editor_ui();
    ImGui::Render();

    ID3D11DeviceContext* d3d_ctx = (ID3D11DeviceContext*)app_d3d_context();
    f32 clear[4] = { 0, 0, 0, 1 };
    theme_bg_rgb(clear);
    d3d_ctx->OMSetRenderTargets(1, &s_ed.rtv, nullptr);
    d3d_ctx->ClearRenderTargetView(s_ed.rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    s_ed.in_render = false;
    ImGui::SetCurrentContext(prev);

    const HWND main_hw = (HWND)app_hwnd();
    const bool main_hidden = !main_hw || IsIconic(main_hw) || !IsWindowVisible(main_hw);
    const f64 now = timer_now();
    const f64 dt = s_ed.last_present_t > 0.0 ? now - s_ed.last_present_t : 1.0;
    if (!main_hidden && (GetForegroundWindow() == main_hw || dt > 0.5)) {
        s_ed.must_pace = false;
        s_ed.fast_streak = 0;
    }
    const UINT sync = (main_hidden || s_ed.must_pace) ? 1u : 0u;
    const HRESULT hr = s_ed.swapchain->Present(sync, 0);
    s_ed.last_present_t = timer_now();
    if (sync == 0u) {
        if (dt > 0.0 && dt < 0.004) {
            if (++s_ed.fast_streak >= 2) s_ed.must_pace = true;
        } else {
            s_ed.fast_streak = 0;
        }
    }
    if (hr == DXGI_STATUS_OCCLUDED) s_ed.occluded = true;

    if (s_ed.pending_destroy) destroy_editor_window();
}

void editor_window_theme_changed() {
    if (!s_ed.hwnd) return;
    s_ed.style_dirty = true;
    apply_ed_title_bar();
    f32 bg[3];
    theme_bg_rgb(bg);
    set_class_background(s_ed.hwnd, bg);
    app_wake();
}

void editor_window_shutdown() {
    if (s_ed.hwnd) destroy_editor_window();
    if (s_ed.class_reg) {
        UnregisterClassW(ED_WND_CLASS, GetModuleHandleW(nullptr));
        s_ed.class_reg = false;
    }
}

bool editor_has_unsaved() {
    for (u32 i = 0; i < s_ed.tab_count; ++i)
        if (s_ed.tabs[i] && text_buf_dirty(&s_ed.tabs[i]->buf)) return true;
    return false;
}

// Dev: ADE_DEV_EDITOR=<path> (and optional ADE_DEV_EDITOR_SHOT=<png>, ADE_DEV_EDITOR_VIM=1, ADE_DEV_EDITOR_MODE=raw|preview|split)
// opens the pop-out editor window on startup in --data-dir scratch runs for scripted visual checks.
namespace {
struct EditorDev {
    bool active;
    bool opened;
    char path[PATH_CAP];
    wchar_t shot[MAX_PATH];
    f64 shot_at;
};
}  // namespace
static EditorDev s_ed_dev;

APP_HOOK(editor_dev_init, HOOK_INIT) {
    if (!paths_scratch()) return;
    const DWORD n = GetEnvironmentVariableA("ADE_DEV_EDITOR", s_ed_dev.path, sizeof(s_ed_dev.path));
    if (!n || n >= sizeof(s_ed_dev.path)) return;
    s_ed_dev.active = true;
    char v[32];
    if (GetEnvironmentVariableA("ADE_DEV_EDITOR_VIM", v, sizeof(v)) > 0 && v[0] == '1') g_config.editor_vim = true;
    if (GetEnvironmentVariableA("ADE_DEV_EDITOR_MODE", v, sizeof(v)) > 0) {
        if (!_stricmp(v, "raw")) g_config.editor_md_mode = ED_MD_RAW;
        else if (!_stricmp(v, "preview")) g_config.editor_md_mode = ED_MD_PREVIEW;
        else if (!_stricmp(v, "split")) g_config.editor_md_mode = ED_MD_SPLIT;
    }
    const DWORD sn = GetEnvironmentVariableW(L"ADE_DEV_EDITOR_SHOT", s_ed_dev.shot, ARRAY_COUNT(s_ed_dev.shot));
    if (sn > 0 && sn < ARRAY_COUNT(s_ed_dev.shot)) s_ed_dev.shot_at = timer_now() + 1.2;
}

APP_HOOK(editor_dev_frame, HOOK_FRAME) {
    if (!s_ed_dev.active) return;
    if (!s_ed_dev.opened) {
        s_ed_dev.opened = true;
        editor_open_file(s_ed_dev.path, 0);
        if (s_ed_dev.shot_at > 0.0) app_wake_in(1.2);
    }
    if (s_ed_dev.shot_at > 0.0 && s_ed.hwnd && timer_now() >= s_ed_dev.shot_at) {
        capture_window_png(s_ed.hwnd, s_ed_dev.shot);
        s_ed_dev.shot_at = 0.0;
    }
}
