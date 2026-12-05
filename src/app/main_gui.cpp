// GUI entry: Win32 window + D3D11 swapchain + Dear ImGui (docking) loop, idle when nothing happens. Modeled on
// sane-win-term / peregrine-decomp main_gui.cpp. Panels and hooks register themselves (app/panel.h).
#include "app/app.h"
#include "app/panel.h"
#include "app/quit.h"
#include "app/shell.h"
#include "app/single_instance.h"
#include "app/theme.h"
#include "acct/accounts.h"
#include "agent/replay.h"
#include "mcp/bridge.h"
#include "zc/str.h"
#include "project/paths.h"
#include "project/skills.h"
#include "zc/timer.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <math.h>
#include <stdlib.h>
#include <crtdbg.h>
#include <atomic>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

AppArgs g_args;

namespace {
struct Gfx {
    ID3D11Device* device;
    ID3D11DeviceContext* ctx;
    IDXGISwapChain* swapchain;
    ID3D11RenderTargetView* rtv;
    UINT resize_w, resize_h;
    bool occluded;
};
struct DevFlags {
    wchar_t shot_path[MAX_PATH];
    f64 shot_at, exit_at;           // 0 = none
};
}  // namespace

constexpr UINT WM_APP_WAKE = WM_APP + 1;

static Gfx s_gfx;
static HWND s_hwnd;
static f32 s_dpi_scale = 1.0f;
static bool s_dpi_changed;
static std::atomic<bool> s_wake_posted;
static f64 s_wake_at;               // 0 = none
static bool s_quit;
static DevFlags s_dev;
static char s_layout_ini[MAX_PATH * 3];     // ImGui docking layout file (empty with --ini none)

// ---- app.h -----------------------------------------------------------------------------------------------

void* app_hwnd() { return s_hwnd; }
f32 app_dpi_scale() { return s_dpi_scale; }
bool app_window_active() { return GetForegroundWindow() == s_hwnd; }

void app_wake() {
    if (!s_wake_posted.exchange(true) && s_hwnd) PostMessageW(s_hwnd, WM_APP_WAKE, 0, 0);
}

void app_wake_in(f64 seconds) {
    const f64 at = timer_now() + seconds;
    if (s_wake_at == 0.0 || at < s_wake_at) s_wake_at = at;
}

void app_quit() { s_quit = true; }

// ---- D3D11 -----------------------------------------------------------------------------------------------

static void create_rtv() {
    ID3D11Texture2D* back = nullptr;
    s_gfx.swapchain->GetBuffer(0, IID_PPV_ARGS(&back));
    s_gfx.device->CreateRenderTargetView(back, nullptr, &s_gfx.rtv);
    back->Release();
}

static void release_rtv() {
    if (s_gfx.rtv) { s_gfx.rtv->Release(); s_gfx.rtv = nullptr; }
}

static bool create_device(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    // BGRA support: CEF's shared textures (browser panel) are B8G8R8A8.
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 1, D3D11_SDK_VERSION,
                                               &sd, &s_gfx.swapchain, &s_gfx.device, nullptr, &s_gfx.ctx);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, 1, D3D11_SDK_VERSION, &sd,
                                           &s_gfx.swapchain, &s_gfx.device, nullptr, &s_gfx.ctx);
    if (FAILED(hr)) return false;
    create_rtv();
    return true;
}

static void destroy_device() {
    release_rtv();
    if (s_gfx.swapchain) s_gfx.swapchain->Release();
    if (s_gfx.ctx) s_gfx.ctx->Release();
    if (s_gfx.device) s_gfx.device->Release();
    s_gfx = {};
}

// For panels that render their own textures (browser): the D3D11 device / context of the UI thread.
void* app_d3d_device() { return s_gfx.device; }
void* app_d3d_context() { return s_gfx.ctx; }

// ---- window ----------------------------------------------------------------------------------------------

static COLORREF to_colorref(const f32 c[3]) {
    return RGB((int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
}

static void style_title_bar(HWND hwnd) {
    const BOOL dark = theme_is_dark();
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    f32 bg[3], fg[3];
    theme_bg_rgb(bg);
    theme_text_rgb(fg);
    const COLORREF caption = to_colorref(bg), text = to_colorref(fg);
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

// Resize border thickness (the invisible part of the frame) at the window's DPI.
static i32 frame_thickness(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // Custom title bar (app/shell.h): the client area extends over the caption; the side / bottom resize borders
    // stay with the system frame (DWM shadow, Windows 11 corners and Snap keep working).
    switch (msg) {
        case WM_NCCALCSIZE:
            if (wp) {
                NCCALCSIZE_PARAMS* p = (NCCALCSIZE_PARAMS*)lp;
                const LONG top = p->rgrc[0].top;
                DefWindowProcW(hwnd, msg, wp, lp);
                p->rgrc[0].top = top + (IsZoomed(hwnd) ? frame_thickness(hwnd) : 0);
                return 0;
            }
            break;
        case WM_NCHITTEST: {
            const LRESULT r = DefWindowProcW(hwnd, msg, wp, lp);
            if (r != HTCLIENT) return r;
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            return shell_hit_test(pt.x, pt.y);
        }
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (wp == HTMAXBUTTON) return 0;        // our own button: no classic caption button drawing
            break;
        case WM_NCLBUTTONUP:
            if (wp == HTMAXBUTTON) {
                ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
                return 0;
            }
            break;
    }
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) { s_gfx.resize_w = LOWORD(lp); s_gfx.resize_h = HIWORD(lp); }
            return 0;
        case WM_DPICHANGED: {
            s_dpi_scale = HIWORD(wp) / 96.0f;
            s_dpi_changed = true;
            const RECT* r = (const RECT*)lp;
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (lp && !wcscmp((const wchar_t*)lp, L"ImmersiveColorSet")) theme_system_changed();
            break;
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_CLOSE:
            quit_close_window();        // X, Alt+F4, the taskbar's Close: to the tray, or quit (asking first)
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    if (quit_wnd_msg(hwnd, msg, wp, lp)) return 0;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Dev: PNG of the app window only (PrintWindow, never the screen).
static bool capture_window_png(HWND hwnd, const wchar_t* path) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return false;
    HDC wdc = GetDC(hwnd);
    HDC mdc = CreateCompatibleDC(wdc);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(wdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mdc, bmp);
    const BOOL ok = PrintWindow(hwnd, mdc, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT */);
    SelectObject(mdc, old);
    bool saved = false;
    if (ok && bits) {
        IWICImagingFactory* f = nullptr;
        IWICStream* st = nullptr;
        IWICBitmapEncoder* enc = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
            SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(path, GENERIC_WRITE)) &&
            SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
            SUCCEEDED(frame->SetSize((UINT)w, (UINT)h))) {
            // PrintWindow leaves alpha undefined: make it opaque and write BGRA (PNG's native 32-bit format).
            for (int i = 0; i < w * h; ++i) ((u8*)bits)[i * 4 + 3] = 0xFF;
            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
            saved = SUCCEEDED(frame->SetPixelFormat(&fmt)) && IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA) &&
                    SUCCEEDED(frame->WritePixels((UINT)h, (UINT)w * 4, (UINT)(w * h * 4), (BYTE*)bits)) && SUCCEEDED(frame->Commit()) &&
                    SUCCEEDED(enc->Commit());
        }
        if (frame) frame->Release();
        if (enc) enc->Release();
        if (st) st->Release();
        if (f) f->Release();
    }
    DeleteObject(bmp);
    DeleteDC(mdc);
    ReleaseDC(hwnd, wdc);
    return saved;
}

// ---- frame -----------------------------------------------------------------------------------------------

static void draw_frame() {
    shell_draw();               // title bar, sidebar, cards and the docked panels (app/shell.h)
    hooks_run(HOOK_FRAME);
}

// ---- entry ---------------------------------------------------------------------------------------------

// Scripted runs (--shot / --exit-after) never stop on a modal dialog: asserts (ImGui's IM_ASSERT is assert()) and
// CRT errors go to stderr and the debugger, abort() and crashes show no message box / WER dialog.
static void quiet_errors() {
    _set_error_mode(_OUT_TO_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG | _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG | _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
}

static void parse_args(int argc, wchar_t** argv) {
    auto ms_arg = [](const wchar_t* s) { return _wtoi(s) > 0 ? _wtoi(s) / 1000.0 : 0.0; };
    f64 after = 1.0, exit_after = 0.0;
    bool shot = false;
    for (int i = 1; i < argc; ++i) {
        const wchar_t* a = argv[i];
        const bool has_value = i + 1 < argc;
        if (!wcscmp(a, L"--ini") && has_value) {
            ++i;
            if (!_wcsicmp(argv[i], L"none")) g_args.ini_none = true;
            else {
                wchar_t full[MAX_PATH];
                GetFullPathNameW(argv[i], MAX_PATH, full, nullptr);
                utf8_from_wide_trunc(g_args.ini_path, sizeof(g_args.ini_path), full);
            }
        } else if (!wcscmp(a, L"--data-dir") && has_value) {
            wchar_t full[MAX_PATH];
            GetFullPathNameW(argv[++i], MAX_PATH, full, nullptr);
            utf8_from_wide_trunc(g_args.data_dir, sizeof(g_args.data_dir), full);
        } else if (!wcscmp(a, L"--prompt") && has_value) {
            utf8_from_wide_trunc(g_args.prompt, sizeof(g_args.prompt), argv[++i]);
        } else if (!wcscmp(a, L"--fake-provider") && has_value) {
            wchar_t full[MAX_PATH];
            GetFullPathNameW(argv[++i], MAX_PATH, full, nullptr);
            utf8_from_wide_trunc(g_args.fake_provider, sizeof(g_args.fake_provider), full);
        } else if (!wcscmp(a, L"--shot") && has_value) {
            GetFullPathNameW(argv[++i], MAX_PATH, s_dev.shot_path, nullptr);
            shot = true;
        } else if (!wcscmp(a, L"--after") && has_value) {
            after = ms_arg(argv[++i]);
        } else if (!wcscmp(a, L"--exit-after") && has_value) {
            exit_after = ms_arg(argv[++i]);
            if (exit_after == 0.0) exit_after = 0.001;
        }
    }
    const f64 t0 = timer_now();
    if (shot) s_dev.shot_at = t0 + after;
    if (exit_after > 0.0) s_dev.exit_at = t0 + exit_after;
    g_args.scripted = shot || exit_after > 0.0;
    if (g_args.scripted) quiet_errors();
}

static void layout_ini_path() {
    s_layout_ini[0] = 0;
    if (g_args.ini_none) return;
    if (!paths_config_file("layout.ini", s_layout_ini, sizeof(s_layout_ini))) s_layout_ini[0] = 0;
}

static bool is_user_input(UINT msg) {
    return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_MOUSELEAVE ||
           msg == WM_NCMOUSEMOVE || msg == WM_NCMOUSELEAVE || msg == WM_NCLBUTTONDOWN || msg == WM_NCLBUTTONUP || msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_INPUTLANGCHANGE ||
           msg == WM_SIZE || msg == WM_ACTIVATE || msg == WM_DPICHANGED || msg == WM_SETTINGCHANGE;
}

static f64 earliest(f64 a, f64 b) { return a == 0.0 ? b : b == 0.0 ? a : (a < b ? a : b); }

extern "C" IMAGE_DOS_HEADER __ImageBase;
void* app_module() { return &__ImageBase; }

// Note: ade.exe (CEF's bootstrap) has already made its own folder the current directory, so relative paths in the
// dev flags resolve against the program folder.
int app_main(void* exe_instance, int show) {
    HINSTANCE inst = (HINSTANCE)exe_instance;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    // Helper mode before any window / COM setup: stdio <-> named pipe relay to our in-process MCP servers.
    for (int i = 1; argv && i < argc; ++i)
        if (!wcscmp(argv[i], L"--mcp-bridge")) return mcp_bridge_main(argc, argv);
    if (argv) parse_args(argc, argv);
    if (argv) LocalFree(argv);
    paths_init(g_args.data_dir, g_args.ini_path, g_args.ini_none);
    if (!instance_claim()) return 0;       // another Overseer owns this data folder: it was brought to the front
    acct_set_cred_prefix(paths_cred_prefix());
    if (g_args.fake_provider[0]) agent_set_replay_dir(g_args.fake_provider);    // recorded streams, no network
    if (g_args.data_dir[0]) {       // scratch runs: never read the user's home skill folders
        static const SkillSources scratch = { nullptr, nullptr, "" };
        skills_set_sources(&scratch);
    }

    ImGui_ImplWin32_EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    layout_ini_path();
    io.IniFilename = s_layout_ini[0] ? s_layout_ini : nullptr;
    shell_init();               // its layout section is read with the ini on the first frame
    io.LogFilename = nullptr;

    s_dpi_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
    f32 bg[3];
    theme_bg_rgb(bg);
    // App icon from our dll's resources (gui.rc), big + small sizes picked by the system.
    HMODULE res = (HMODULE)app_module();
    HICON icon = (HICON)LoadImageW(res, L"ADE_ICON", IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    HICON icon_sm = (HICON)LoadImageW(res, L"ADE_ICON", IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, wnd_proc, 0, 0, inst, icon, LoadCursorW(nullptr, IDC_ARROW),
                       CreateSolidBrush(to_colorref(bg)), nullptr, L"multi-acc-ade", icon_sm };
    RegisterClassExW(&wc);
    const int w = (int)(1400 * s_dpi_scale), h = (int)(880 * s_dpi_scale);
    s_hwnd = CreateWindowW(wc.lpszClassName, paths_dev_build() ? L"Overseer (dev)" : L"Overseer", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, inst, nullptr);
    if (!s_hwnd || !create_device(s_hwnd)) {
        MessageBoxW(nullptr, L"Failed to create a Direct3D 11 device.", L"Overseer", MB_ICONERROR);
        return 1;
    }
    style_title_bar(s_hwnd);
    SetWindowPos(s_hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(s_hwnd, g_args.scripted ? SW_SHOWNOACTIVATE : show);
    instance_set_window(s_hwnd);
    UpdateWindow(s_hwnd);
    s_dpi_scale = ImGui_ImplWin32_GetDpiScaleForHwnd(s_hwnd);
    theme_apply_style(s_dpi_scale);
    ImGui_ImplWin32_Init(s_hwnd);
    ImGui_ImplDX11_Init(s_gfx.device, s_gfx.ctx);
    theme_load_fonts();
    if (g_fonts.regular) io.FontDefault = g_fonts.regular;
    hooks_run(HOOK_INIT);

    // Frame pacing: frames at vsync while there is input (and for a second after it), otherwise one frame per
    // wake-up (workers call app_wake, app_wake_in deadlines) and sleep in MsgWaitForMultipleObjectsEx in between.
    f64 last_input = timer_now();
    while (!s_quit) {
        bool woke = false;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { s_quit = true; break; }
            if (msg.message == WM_APP_WAKE && msg.hwnd == s_hwnd) { woke = true; continue; }
            if (!msg_hooks_run(&msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (is_user_input(msg.message)) last_input = timer_now();     // timers / posted work don't keep frames going
        }
        s_wake_posted = false;
        if (s_quit) break;
        const bool minimized = IsIconic(s_hwnd) || !IsWindowVisible(s_hwnd);     // hidden: in the tray
        const bool occluded = minimized || (s_gfx.occluded && s_gfx.swapchain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED);
        const f64 now = timer_now();
        if (s_dev.exit_at != 0.0 && now >= s_dev.exit_at && (s_dev.shot_at == 0.0 || s_dev.shot_at > now || occluded)) break;
        if (occluded && s_wake_at != 0.0 && now >= s_wake_at) s_wake_at = 0.0;
        const bool redraw_due = (s_wake_at != 0.0 && now >= s_wake_at) || (s_dev.shot_at != 0.0 && now >= s_dev.shot_at);
        if (occluded || (!woke && !redraw_due && now - last_input > 1.0)) {
            f64 deadline = s_dev.exit_at;
            if (!occluded) deadline = earliest(deadline, earliest(s_wake_at, s_dev.shot_at));
            DWORD timeout = INFINITE;
            if (deadline != 0.0) timeout = deadline > now ? (DWORD)ceil((deadline - now) * 1000.0) : 0;
            if (occluded && !minimized && timeout > 250) timeout = 250;     // un-occlusion sends no message
            MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        if (s_wake_at != 0.0 && now >= s_wake_at) s_wake_at = 0.0;
        s_gfx.occluded = false;
        if (s_dpi_changed || theme_take_change()) {
            theme_apply_style(s_dpi_scale);
            style_title_bar(s_hwnd);
            s_dpi_changed = false;
        }
        if (s_gfx.resize_w && s_gfx.resize_h) {
            release_rtv();
            s_gfx.swapchain->ResizeBuffers(0, s_gfx.resize_w, s_gfx.resize_h, DXGI_FORMAT_UNKNOWN, 0);
            s_gfx.resize_w = s_gfx.resize_h = 0;
            create_rtv();
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        draw_frame();
        ImGui::Render();
        f32 clear[4] = { 0, 0, 0, 1 };
        theme_bg_rgb(clear);
        s_gfx.ctx->OMSetRenderTargets(1, &s_gfx.rtv, nullptr);
        s_gfx.ctx->ClearRenderTargetView(s_gfx.rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        s_gfx.occluded = s_gfx.swapchain->Present(1, 0) == DXGI_STATUS_OCCLUDED;
        if (s_dev.shot_at != 0.0 && timer_now() >= s_dev.shot_at) {
            capture_window_png(s_hwnd, s_dev.shot_path);
            s_dev.shot_at = 0.0;
        }
    }

    instance_set_window(nullptr);         // a launch from now on waits for this process to exit
    hooks_run(HOOK_SHUTDOWN);
    if (io.IniFilename) ImGui::SaveIniSettingsToDisk(io.IniFilename);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device();
    DestroyWindow(s_hwnd);
    UnregisterClassW(wc.lpszClassName, inst);
    CoUninitialize();
    return 0;
}
