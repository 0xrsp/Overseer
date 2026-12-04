// CEF lifetime in the GUI process: load check, cef_initialize (external message pump, windowless rendering),
// pumping (frame hook + a thread timer that also runs while the window is minimized), shutdown.
#include "app/cef_internal.h"
#include "app/app.h"
#include "app/panel.h"
#include "core/str.h"
#include "core/timer.h"
#include "config/file_io.h"
#include "project/paths.h"
#include "include/cef_api_hash.h"
#include "include/capi/cef_app_capi.h"
#include "include/capi/cef_browser_process_handler_capi.h"
#include <windows.h>
#include <stdio.h>

namespace {
struct AppObj { cef_app_t cef; CefRefCount rc; };
struct ProcHandler { cef_browser_process_handler_t cef; CefRefCount rc; };
}  // namespace

static AppObj s_app;
static ProcHandler s_proc;
static std::atomic<u8> s_state{ BROWSER_OFF };
static char s_reason[512];
static DWORD s_ui_tid;
static std::atomic<i64> s_due_us{ INT64_MAX };     // next requested pump (timer_now µs); INT64_MAX = none
static i32 s_pump_depth;
static f64 s_last_pump;
static UINT_PTR s_timer;
static UINT s_timer_ms;
static char s_root[PATH_CAP];                       // <data>\browser
static bool s_hidden_ready;                         // on_context_initialized ran

u8 browser_state() { return s_state.load(std::memory_order_acquire); }
const char* browser_unavailable_reason() { return browser_state() == BROWSER_UNAVAILABLE ? s_reason : ""; }
bool cef_on_ui_thread() { return GetCurrentThreadId() == s_ui_tid; }
bool cef_in_pump() { return s_pump_depth > 0; }
const char* cef_data_root() { return s_root; }

void cef_set_unavailable(const char* why) {
    str_copy(s_reason, sizeof(s_reason), why);
    s_state.store(BROWSER_UNAVAILABLE, std::memory_order_release);
}

static i64 now_us() { return (i64)(timer_now() * 1e6); }

// ---- pumping ----------------------------------------------------------------------------------------------

void cef_pump_once() {
    if (s_pump_depth || browser_state() != BROWSER_READY) return;
    s_due_us.store(INT64_MAX, std::memory_order_relaxed);
    ++s_pump_depth;
    cef_do_message_loop_work();
    --s_pump_depth;
    s_last_pump = timer_now();
}

static void CALLBACK pump_timer(HWND, UINT, UINT_PTR, DWORD);

// Thread timer: catches pump requests from other threads and keeps CEF running while frames aren't drawn
// (minimized / occluded window). 30 Hz while tabs exist, else 1 Hz.
static void timer_arm() {
    if (!s_ui_tid || browser_state() != BROWSER_READY) return;
    UINT ms = cef_tabs_alive() ? 33 : 1000;
    const i64 due = s_due_us.load(std::memory_order_relaxed);
    if (due != INT64_MAX) {
        const i64 d = (due - now_us()) / 1000;
        if (d < (i64)ms) ms = d < USER_TIMER_MINIMUM ? USER_TIMER_MINIMUM : (UINT)d;
    }
    if (s_timer && ms == s_timer_ms) return;
    s_timer = SetTimer(nullptr, s_timer, ms, pump_timer);
    s_timer_ms = ms;
}

static void pump_if_due(bool safety) {
    if (browser_state() != BROWSER_READY || s_pump_depth) return;
    const i64 due = s_due_us.load(std::memory_order_relaxed);
    const bool idle_pump = safety && cef_tabs_alive() && timer_now() - s_last_pump >= 0.1;
    if (due <= now_us() || idle_pump) cef_pump_once();
}

static void CALLBACK pump_timer(HWND, UINT, UINT_PTR, DWORD) {
    if (s_pump_depth) return;       // WM_TIMER dispatched from inside CEF's own message pumping
    cef_marshal_run();
    pump_if_due(true);
    cef_tabs_frame();
    timer_arm();
}

static void CEF_CALLBACK on_schedule_pump(cef_browser_process_handler_t*, int64_t delay_ms) {
    if (delay_ms < 0) delay_ms = 0;
    if (delay_ms > 60000) delay_ms = 60000;
    const i64 due = now_us() + delay_ms * 1000;
    i64 cur = s_due_us.load(std::memory_order_relaxed);
    while (due < cur && !s_due_us.compare_exchange_weak(cur, due, std::memory_order_relaxed)) {}
    if (delay_ms == 0 || !cef_on_ui_thread()) app_wake();
    else app_wake_in(delay_ms / 1000.0);
}

static void CEF_CALLBACK on_context_initialized(cef_browser_process_handler_t*) { s_hidden_ready = true; }

static cef_browser_process_handler_t* CEF_CALLBACK get_proc_handler(cef_app_t*) { return cef_ref_out(&s_proc.cef); }

// ---- init -------------------------------------------------------------------------------------------------

static bool exe_dir(wchar_t* out, u32 cap) {
    const DWORD n = GetModuleFileNameW(nullptr, out, cap);
    if (!n || n >= cap) return false;
    wchar_t* slash = wcsrchr(out, L'\\');
    if (!slash) return false;
    *slash = 0;
    return true;
}

static bool file_exists_w(const wchar_t* dir, const wchar_t* name) {
    wchar_t p[MAX_PATH * 2];
    _snwprintf_s(p, ARRAY_COUNT(p), _TRUNCATE, L"%s\\%s", dir, name);
    const DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool cef_start() {
    wchar_t dir[MAX_PATH];
    if (!exe_dir(dir, MAX_PATH)) { cef_set_unavailable("can't locate the program folder"); return false; }
    const wchar_t* need[] = { L"libcef.dll", L"chrome_elf.dll", L"icudtl.dat", L"v8_context_snapshot.bin", L"resources.pak", L"ade-cef.exe" };
    for (const wchar_t* n : need) {
        if (!file_exists_w(dir, n)) {
            char n8[64], msg[160];
            utf8_from_wide(n8, sizeof(n8), n);
            snprintf(msg, sizeof(msg), "CEF runtime file missing next to ade.exe: %s", n8);
            cef_set_unavailable(msg);
            return false;
        }
    }
    wchar_t lib[MAX_PATH * 2];
    _snwprintf_s(lib, ARRAY_COUNT(lib), _TRUNCATE, L"%s\\libcef.dll", dir);
    HMODULE m = LoadLibraryExW(lib, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {
        char msg[128];
        snprintf(msg, sizeof(msg), "libcef.dll failed to load (error %lu)", GetLastError());
        cef_set_unavailable(msg);
        return false;
    }
    // Checked through GetProcAddress first: a delay-load failure would be a crash, not an error.
    typedef const char* (*ApiHashFn)(int, int);
    ApiHashFn api_hash = (ApiHashFn)(void*)GetProcAddress(m, "cef_api_hash");
    const char* hash = api_hash ? api_hash(CEF_API_VERSION, 0) : nullptr;
    if (!hash || strcmp(hash, CEF_API_HASH_PLATFORM) != 0) {
        cef_set_unavailable("libcef.dll is not the CEF build ade was compiled against");
        return false;
    }

    if (!path_join(s_root, sizeof(s_root), paths_data_dir(), "browser") || !dir_create_all(s_root)) {
        cef_set_unavailable("can't create the browser profile folder");
        return false;
    }
    cef_profiles_wipe_pending(s_root);
    char cache8[PATH_CAP], log8[PATH_CAP];
    path_join(cache8, sizeof(cache8), s_root, "default");
    paths_data_file("cef.log", log8, sizeof(log8));
    wchar_t helper[MAX_PATH * 2];
    _snwprintf_s(helper, ARRAY_COUNT(helper), _TRUNCATE, L"%s\\ade-cef.exe", dir);

    cef_ref_init(&s_proc);
    s_proc.cef.on_schedule_message_pump_work = on_schedule_pump;
    s_proc.cef.on_context_initialized = on_context_initialized;
    cef_ref_init(&s_app);
    s_app.cef.get_browser_process_handler = get_proc_handler;

    cef_settings_t st = {};
    st.size = sizeof(st);
    st.no_sandbox = 1;                      // see cmake/cef.cmake: no sandbox with a separate subprocess exe
    st.browser_subprocess_path = cef_str_view(helper, wcslen(helper));
    st.multi_threaded_message_loop = 0;
    st.external_message_pump = 1;
    st.windowless_rendering_enabled = 1;
    st.command_line_args_disabled = 1;      // ade's own command line never becomes Chromium switches
    st.root_cache_path = cef_str_from_utf8(s_root);
    st.cache_path = cef_str_from_utf8(cache8);
    st.persist_session_cookies = 0;
    st.log_file = cef_str_from_utf8(log8);
    st.log_severity = LOGSEVERITY_WARNING;
    st.background_color = 0xFFFFFFFFu;
    cef_main_args_t args = {};
    args.instance = GetModuleHandleW(nullptr);
    s_ui_tid = GetCurrentThreadId();
    const int ok = cef_initialize(&args, &st, cef_ref_out(&s_app.cef), nullptr);
    cef_str_free(&st.root_cache_path);
    cef_str_free(&st.cache_path);
    cef_str_free(&st.log_file);
    if (!ok) {
        char msg[160];
        snprintf(msg, sizeof(msg), "CEF failed to start (code %d; is another ade using this data folder?)", cef_get_exit_code());
        cef_set_unavailable(msg);
        return false;
    }
    s_state.store(BROWSER_READY, std::memory_order_release);
    timer_arm();
    return true;
}

APP_HOOK(cef_init_hook, HOOK_INIT) {
    s_ui_tid = GetCurrentThreadId();
    char env[8];
    if (GetEnvironmentVariableA("ADE_BROWSER_OFF", env, sizeof(env))) {
        cef_set_unavailable("disabled by ADE_BROWSER_OFF");
        return;
    }
    cef_start();
}

APP_HOOK(cef_frame_hook, HOOK_FRAME) {
    cef_marshal_run();
    if (browser_state() != BROWSER_READY) return;
    pump_if_due(false);
    cef_tabs_frame();
    const i64 due = s_due_us.load(std::memory_order_relaxed);
    if (due != INT64_MAX) {
        const f64 d = (due - now_us()) / 1e6;
        app_wake_in(d > 0 ? d : 0.0);
    }
    timer_arm();
}

APP_HOOK(cef_shutdown_hook, HOOK_SHUTDOWN) {
    const u8 st = browser_state();
    s_state.store(BROWSER_SHUTDOWN, std::memory_order_release);
    cef_marshal_shutdown();
    if (st != BROWSER_READY) return;
    s_state.store(BROWSER_READY, std::memory_order_release);   // pumping below needs READY
    cef_tabs_close_all();
    const f64 t0 = timer_now();
    while (cef_tabs_alive() && timer_now() - t0 < 3.0) {
        cef_pump_once();
        Sleep(2);
    }
    cef_cdp_shutdown();
    cef_tabs_release_contexts();
    for (int i = 0; i < 10; ++i) { cef_pump_once(); Sleep(1); }
    s_state.store(BROWSER_SHUTDOWN, std::memory_order_release);
    if (s_timer) KillTimer(nullptr, s_timer);
    s_timer = 0;
    cef_shutdown();
}

bool cef_context_ready() { return s_hidden_ready; }
