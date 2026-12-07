// GUI entry: Win32 window + D3D11 swapchain + Dear ImGui (docking) loop, idle when nothing happens. Modeled on
// sane-win-term / peregrine-decomp main_gui.cpp. Panels and hooks register themselves (app/panel.h).
#include "app/app.h"
#include "app/editor_window.h"
#include "app/panel.h"
#include "app/quit.h"
#include "app/shell.h"
#include "app/single_instance.h"
#include "app/theme.h"
#include "app/update.h"
#include "acct/accounts.h"
#include "agent/replay.h"
#include "mcp/bridge.h"
#include "zc/str.h"
#include "project/paths.h"
#include "project/skills.h"
#include "zc/capture.h"
#include "zc/dialogs.h"
#include "zc/gfx.h"
#include "zc/http.h"
#include "zc/timer.h"
#include "zc/win_style.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "sane_term.h"
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

AppArgs g_args;

namespace {
struct DevFlags {
    wchar_t shot_path[MAX_PATH];
    f64 shot_at, exit_at;           // 0 = none
};
}  // namespace

static Gfx s_gfx;
static HWND s_hwnd;
static f32 s_dpi_scale = 1.0f;
static bool s_dpi_changed;
static bool s_quit;
static DevFlags s_dev;
static char s_layout_ini[MAX_PATH * 3];     // ImGui docking layout file (empty with --ini none)

// ---- app.h -----------------------------------------------------------------------------------------------

void* app_hwnd() { return s_hwnd; }
f32 app_dpi_scale() { return s_dpi_scale; }
bool app_window_active() { return GetForegroundWindow() == s_hwnd; }

void app_quit() { s_quit = true; }

// ---- exit ------------------------------------------------------------------------------------------------

namespace {
constexpr u32 EXIT_WORK_MAX = 128;
constexpr f64 EXIT_GRACE_S = 3.0;       // agents / MCP servers get 1.5 s after their stdin closes, then the job ends
struct ExitWork {
    void (*fn)(void* user);
    void* user;
};
}  // namespace

static ExitWork s_exit_work[EXIT_WORK_MAX];
static HANDLE s_exit_threads[EXIT_WORK_MAX];
static u32 s_exit_count;
static f64 s_exit_t0;

static DWORD WINAPI exit_work_thread(void* p) {
    const ExitWork* w = (const ExitWork*)p;
    w->fn(w->user);
    return 0;
}

void app_exit_work(void (*fn)(void* user), void* user) {
    HANDLE t = nullptr;
    if (s_exit_count < EXIT_WORK_MAX) {
        s_exit_work[s_exit_count] = { fn, user };
        t = CreateThread(nullptr, 256 * 1024, exit_work_thread, &s_exit_work[s_exit_count], STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    }
    if (!t) {
        fn(user);
        return;
    }
    if (!s_exit_count) s_exit_t0 = timer_now();
    s_exit_threads[s_exit_count++] = t;
}

static void exit_work_wait() {
    const f64 deadline = s_exit_t0 + EXIT_GRACE_S;
    for (u32 i = 0; i < s_exit_count; i += MAXIMUM_WAIT_OBJECTS) {
        const u32 n = s_exit_count - i < MAXIMUM_WAIT_OBJECTS ? s_exit_count - i : MAXIMUM_WAIT_OBJECTS;
        const f64 left = deadline - timer_now();
        WaitForMultipleObjects(n, &s_exit_threads[i], TRUE, left > 0.0 ? (DWORD)(left * 1000.0) : 0);
    }
}

// For panels that render their own textures (browser): the D3D11 device / context of the UI thread.
void* app_d3d_device() { return s_gfx.device; }
void* app_d3d_context() { return s_gfx.ctx; }

// ---- window ----------------------------------------------------------------------------------------------

static void apply_title_bar(HWND hwnd) {
    f32 bg[3], fg[3];
    theme_bg_rgb(bg);
    theme_text_rgb(fg);
    style_title_bar(hwnd, theme_is_dark(), bg, fg);
}

// Resize border thickness (the invisible part of the frame) at the window's DPI.
static i32 frame_thickness(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

static intptr_t wnd_proc_inner(void* hwnd_, u32 msg, uintptr_t wp, intptr_t lp) {
    const HWND hwnd = (HWND)hwnd_;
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
            gfx_on_size(&s_gfx, wp, lp);
            return 0;
        case WM_DPICHANGED:
            s_dpi_scale = win_dpi_changed(hwnd, wp, lp, s_dpi_scale, DPI_TRUST_PARAMS);
            s_dpi_changed = true;
            return 0;
        case WM_SETTINGCHANGE:
            if (win_is_theme_change(msg, lp)) theme_system_changed();
            break;
        case WM_KILLFOCUS:
            sane::focus_lost();
            break;
        case WM_SYSCOMMAND:
            if (win_suppress_keymenu(wp, lp, false)) return 0;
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

// The terminal library tells real input from posted / injected input around every message (sane_term.h).
static LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    return sane::wnd_proc(hwnd, msg, wp, lp, wnd_proc_inner);
}

// ---- frame -----------------------------------------------------------------------------------------------

static void draw_frame() {
    shell_draw();               // title bar, sidebar, cards and the docked panels (app/shell.h)
    hooks_run(HOOK_FRAME);
    folder_pick_dispatch();     // results of callback-form file / folder dialogs (zc/dialogs.h)
}

// ---- entry ---------------------------------------------------------------------------------------------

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
    if (g_args.scripted) quiet_errors();       // asserts / CRT errors to stderr, no crash dialogs
}

static void layout_ini_path() {
    s_layout_ini[0] = 0;
    if (g_args.ini_none) return;
    if (!paths_config_file("layout.ini", s_layout_ini, sizeof(s_layout_ini))) s_layout_ini[0] = 0;
}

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
    http_set_user_agent("multi-acc-ade/0.1");
    if (!update_init()) return 0;          // applied a pending update and launched the new version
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
                       CreateSolidBrush((COLORREF)to_colorref(bg)), nullptr, L"multi-acc-ade", icon_sm };
    RegisterClassExW(&wc);
    const int w = (int)(1400 * s_dpi_scale), h = (int)(880 * s_dpi_scale);
    s_hwnd = CreateWindowW(wc.lpszClassName, paths_dev_build() ? L"Overseer (dev)" : L"Overseer", WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, w, h, nullptr, nullptr, inst, nullptr);
    // BGRA support: CEF's shared textures (browser panel) are B8G8R8A8.
    if (!s_hwnd || !create_device(&s_gfx, s_hwnd, D3D11_CREATE_DEVICE_BGRA_SUPPORT)) {
        MessageBoxW(nullptr, L"Failed to create a Direct3D 11 device.", L"Overseer", MB_ICONERROR);
        return 1;
    }
    wake_init(s_hwnd);
    folder_pick_set_owner(s_hwnd);
    apply_title_bar(s_hwnd);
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
            if (!msg_hooks_run(&msg)) sane::dispatch_message(&msg);     // keys to the terminal while it has them
            if (is_user_input(msg.message, true)) last_input = timer_now();     // timers / posted work don't keep frames going
        }
        wake_reset_posted();
        if (s_quit) break;
        sane::tick();
        const bool minimized = IsIconic(s_hwnd) || !IsWindowVisible(s_hwnd);     // hidden: in the tray
        const bool occluded = minimized || (s_dev.shot_at == 0.0 && gfx_occluded(&s_gfx));
        const bool ed_vis = editor_window_visible();
        const f64 now = timer_now();
        if (s_dev.exit_at != 0.0 && now >= s_dev.exit_at && (s_dev.shot_at == 0.0 || s_dev.shot_at > now || occluded)) break;
        if (occluded && !ed_vis) wake_clear_due(now);
        const bool redraw_due = wake_due(now) || (s_dev.shot_at != 0.0 && now >= s_dev.shot_at);
        if ((occluded && !ed_vis) || (!woke && !redraw_due && now - last_input > 1.0)) {
            f64 deadline = s_dev.exit_at;
            if (!occluded || ed_vis) deadline = wake_earliest(deadline, wake_earliest(wake_deadline(), s_dev.shot_at));
            const f64 term_due = sane::tick_due_in();     // the terminal's debounced settings save
            if (term_due >= 0.0) deadline = wake_earliest(deadline, now + term_due);
            DWORD timeout = wake_timeout_ms(deadline, now);
            if (((occluded && !minimized) || (editor_window_open() && !ed_vis)) && timeout > 250) timeout = 250;     // un-occlusion sends no message
            MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        wake_clear_due(now);
        if (s_dpi_changed || theme_take_change()) {
            theme_apply_style(s_dpi_scale);
            apply_title_bar(s_hwnd);
            editor_window_theme_changed();
            s_dpi_changed = false;
        }
        if (!occluded) {
            s_gfx.occluded = false;
            gfx_apply_resize(&s_gfx);
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            sane::new_frame();     // ImGui::NewFrame + the terminal's input trust bookkeeping
            draw_frame();
            sane::end_frame();
            ImGui::Render();
            f32 clear[4] = { 0, 0, 0, 1 };
            theme_bg_rgb(clear);
            gfx_clear(&s_gfx, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            gfx_present(&s_gfx, 1);
            if (s_gfx.occluded && s_dev.shot_at != 0.0) Sleep(16);
            if (s_dev.shot_at != 0.0 && timer_now() >= s_dev.shot_at) {
                capture_window_png(s_hwnd, s_dev.shot_path);
                s_dev.shot_at = 0.0;
            }
            sane::after_frame();      // the terminal's folder picker, outside the frame
        }
        if (editor_window_visible()) editor_window_render();
    }

    // Exit: the window goes away now; what follows only persists state and lets children end gracefully (in parallel,
    // bounded: app_exit_work). Memory, GPU objects, handles and child processes (kill-on-close job objects) are left
    // to the OS: freeing them one by one only delays the exit.
    ShowWindow(s_hwnd, SW_HIDE);
    instance_set_window(nullptr);         // a launch from now on waits for this process to exit
    editor_window_shutdown();             // saves placement before state_shutdown and destroys secondary ImGuiContext before main
    hooks_run(HOOK_SHUTDOWN);
    if (io.IniFilename) ImGui::SaveIniSettingsToDisk(io.IniFilename);
    exit_work_wait();
    update_shutdown();                     // last: applies a scheduled update and starts the new version
    fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), 0);     // no DLL detach / atexit: threads still running can't hang the exit
    return 0;
}
