// CEF lifetime in the GUI process: load check, cef_initialize (sandboxed subprocesses, external message pump,
// windowless rendering), pumping (frame hook + a thread timer that also runs while the window is minimized),
// shutdown. Subprocesses start in cef_main.cpp.
#include "app/cef_internal.h"
#include "app/app.h"
#include "app/panel.h"
#include "app/single_instance.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "config/file_io.h"
#include "project/paths.h"
#include "include/cef_api_hash.h"
#include "include/capi/cef_app_capi.h"
#include "include/capi/cef_browser_process_handler_capi.h"
#include "include/capi/cef_command_line_capi.h"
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
static char s_root[PATH_CAP];                       // <data>\browser (browser-dev in dev builds)
static bool s_hidden_ready;                         // on_context_initialized ran

u8 browser_state() { return s_state.load(std::memory_order_acquire); }
const char* browser_unavailable_reason() { return browser_state() == BROWSER_UNAVAILABLE ? s_reason : ""; }
bool cef_on_ui_thread() { return GetCurrentThreadId() == s_ui_tid; }
const char* cef_data_root() { return s_root; }

void cef_set_unavailable(const char* why) {
    str_copy(s_reason, sizeof(s_reason), why);
    s_state.store(BROWSER_UNAVAILABLE, std::memory_order_release);
}

static void CEF_CALLBACK on_schedule_pump(cef_browser_process_handler_t*, int64_t delay_ms) { cef_pump_request(delay_ms); }

// Browser process switches (ade's own command line never reaches Chromium: command_line_args_disabled). No
// background traffic to Google services (component updater, variations, Safe Browsing list downloads, domain
// reliability), no extensions installed through the registry, no first-run work.
static void CEF_CALLBACK on_before_command_line(cef_app_t*, const cef_string_t* process_type, cef_command_line_t* cl) {
    if (!process_type || !process_type->length) {
        const wchar_t* sw[] = { L"disable-background-networking", L"disable-component-update", L"disable-domain-reliability",
                                L"disable-extensions", L"no-first-run", L"no-default-browser-check" };
        for (const wchar_t* s : sw) {
            const cef_string_t n = cef_str_view(s, wcslen(s));
            cl->append_switch(cl, &n);
        }
        // Chrome's AI-mode eligibility check (google.com/async/folae at start-up), network-time queries
        // (clients2.google.com/time) and the start-up preconnect to the default search engine. Checked with
        // ADE_BROWSER_NETLOG on CEF 158: no connections left besides the pages themselves (and WPAD lookups).
        const wchar_t* df = L"AimEnabled,AiMode,AiModeEligibility,AimServerEligibilityEnabled,AimServerRequestOnStartupEnabled,"
                            L"AimServerRequestOnIdentityChangeEnabled,NetworkTimeServiceQuerying,PreconnectToSearch,"
                            L"PreconnectFromKeyedService,MediaRouter,DialMediaRouteProvider,CastMediaRouteProvider";
        const cef_string_t dn = cef_str_view(L"disable-features", 16), dv = cef_str_view(df, wcslen(df));
        cl->append_switch_with_value(cl, &dn, &dv);
        // Dev: ADE_BROWSER_NETLOG=<file> writes Chromium's net log (what the browser connects to).
        wchar_t netlog[MAX_PATH];
        const DWORD nl = GetEnvironmentVariableW(L"ADE_BROWSER_NETLOG", netlog, MAX_PATH);
        if (nl && nl < MAX_PATH) {
            const cef_string_t n = cef_str_view(L"log-net-log", 11), v = cef_str_view(netlog, nl);
            cl->append_switch_with_value(cl, &n, &v);
        }
    }
    cef_release(cl);
}

static void CEF_CALLBACK on_context_initialized(cef_browser_process_handler_t*) { s_hidden_ready = true; }

// Another launch with our cache folder (instance_claim normally stops it first). CEF's default opens a stock
// Chrome window; show ours instead.
static int CEF_CALLBACK on_relaunch(cef_browser_process_handler_t*, cef_command_line_t* cl, const cef_string_t*) {
    cef_release(cl);
    instance_activate(app_hwnd());
    return 1;
}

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

// The sandbox code is split between ade.exe (CEF's bootstrap) and libcef.dll: both must come from the same CEF build
// (same sandbox compatibility hash), like CefScopedLibraryLoader checks. Through GetProcAddress, as above.
static bool sandbox_matches(HMODULE libcef) {
    const cef_version_info_t* boot = cef_boot_version();
    if (!boot || boot->size < CEF_VERSION_INFO_SIZE_WITH_SANDBOX_HASH || !boot->sandbox_compat_hash[0]) return true;
    typedef void (*VersionAllFn)(cef_version_info_t*);
    VersionAllFn version_all = (VersionAllFn)(void*)GetProcAddress(libcef, "cef_version_info_all");
    cef_version_info_t lib = {};
    lib.size = sizeof(lib);
    if (version_all) version_all(&lib);
    if (version_all && lib.size >= CEF_VERSION_INFO_SIZE_WITH_SANDBOX_HASH &&
        !strcmp(lib.sandbox_compat_hash, boot->sandbox_compat_hash))
        return true;
    char msg[200];
    snprintf(msg, sizeof(msg), "libcef.dll (CEF %d.%d.%d) doesn't match Overseer.exe, the CEF %d.%d.%d bootstrap (sandbox hash)",
             lib.cef_version_major, lib.cef_version_minor, lib.cef_version_patch, boot->cef_version_major,
             boot->cef_version_minor, boot->cef_version_patch);
    cef_set_unavailable(msg);
    return false;
}

static bool cef_start() {
    wchar_t dir[MAX_PATH];
    if (!exe_dir(dir, MAX_PATH)) { cef_set_unavailable("can't locate the program folder"); return false; }
    const wchar_t* need[] = { L"libcef.dll", L"icudtl.dat", L"v8_context_snapshot.bin", L"resources.pak" };
    for (const wchar_t* n : need) {
        if (!file_exists_w(dir, n)) {
            char n8[64], msg[160];
            utf8_from_wide_trunc(n8, sizeof(n8), n);
            snprintf(msg, sizeof(msg), "CEF runtime file missing next to Overseer.exe: %s", n8);
            cef_set_unavailable(msg);
            return false;
        }
    }
    wchar_t lib[MAX_PATH * 2];
    _snwprintf_s(lib, ARRAY_COUNT(lib), _TRUNCATE, L"%s\\libcef.dll", dir);
    HMODULE m = LoadLibraryExW(lib, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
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
    if (!sandbox_matches(m)) return false;

    if (!paths_browser_dir(s_root, sizeof(s_root)) || !dir_create_all(s_root)) {
        cef_set_unavailable("can't create the browser profile folder");
        return false;
    }
    cef_profiles_wipe_pending(s_root);
    char cache8[PATH_CAP], log8[PATH_CAP];
    path_join(cache8, sizeof(cache8), s_root, "default");
    paths_data_file(paths_dev_build() ? "cef-dev.log" : "cef.log", log8, sizeof(log8));

    cef_ref_init(&s_proc);
    s_proc.cef.on_schedule_message_pump_work = on_schedule_pump;
    s_proc.cef.on_context_initialized = on_context_initialized;
    s_proc.cef.on_already_running_app_relaunch = on_relaunch;
    cef_ref_init(&s_app);
    s_app.cef.get_browser_process_handler = get_proc_handler;
    s_app.cef.on_before_command_line_processing = on_before_command_line;

    cef_settings_t st = {};
    st.size = sizeof(st);
    // Sandboxed subprocesses: ade.exe (CEF's bootstrap) again, which hands --type= runs to cef_execute_process
    // (cef_main.cpp). No browser_subprocess_path: the sandbox needs the same exe for every process.
    st.no_sandbox = cef_sandbox_info() ? 0 : 1;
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
    const int ok = cef_initialize(&args, &st, cef_ref_out(&s_app.cef), cef_sandbox_info());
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
    cef_kick();
    return true;
}

APP_HOOK(cef_init_hook, HOOK_INIT) {
    s_ui_tid = GetCurrentThreadId();
    cef_pump_init();
    char env[8];
    if (GetEnvironmentVariableA("ADE_BROWSER_OFF", env, sizeof(env))) {
        cef_set_unavailable("disabled by ADE_BROWSER_OFF");
        return;
    }
    cef_start();
}

APP_HOOK(cef_frame_hook, HOOK_FRAME) { cef_pump_frame(); }

// Dev: ADE_BROWSER_TRACE=1 appends lifecycle lines to <data>\cef_trace.txt.
void cef_trace(const char* s) {
    char v[4], p[PATH_CAP];
    if (!GetEnvironmentVariableA("ADE_BROWSER_TRACE", v, sizeof(v)) || !paths_data_file("cef_trace.txt", p, sizeof(p))) return;
    file_append_line(p, s, (u32)strlen(s), true);
    file_append_line(p, "\n", 1, true);
}

APP_HOOK(cef_shutdown_hook, HOOK_SHUTDOWN) {
    cef_trace("shutdown: start");
    const u8 st = browser_state();
    s_state.store(BROWSER_SHUTDOWN, std::memory_order_release);
    cef_marshal_shutdown();
    if (st != BROWSER_READY) {
        cef_pump_shutdown();
        return;
    }
    s_state.store(BROWSER_READY, std::memory_order_release);   // pumping below needs READY
    cef_tabs_close_all();
    const f64 t0 = timer_now();
    while (cef_tabs_alive() && timer_now() - t0 < 3.0) {
        cef_pump_once();
        Sleep(2);
    }
    cef_trace(cef_tabs_alive() ? "shutdown: tabs still open" : "shutdown: tabs closed");
    cef_cdp_shutdown();
    cef_tabs_release_contexts();
    cef_trace("shutdown: contexts released");
    for (int i = 0; i < 10; ++i) { cef_pump_once(); Sleep(1); }
    cef_trace("shutdown: cef_shutdown");
    s_state.store(BROWSER_SHUTDOWN, std::memory_order_release);
    cef_shutdown();
    cef_trace("shutdown: done");
    cef_pump_shutdown();
}

bool cef_context_ready() { return s_hidden_ready; }
