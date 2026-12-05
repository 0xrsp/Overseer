// ade.dll's entry point (DESIGN.md 8). ade.exe is CEF's prebuilt bootstrap: it holds the Windows sandbox, loads
// ade.dll from its own folder and calls RunWinMain in every process: the GUI, `ade.exe --mcp-bridge <pipe>`, and
// every CEF subprocess (renderer, GPU, utility: ade.exe again, with --type=). Subprocesses go straight to
// cef_execute_process. They may run sandboxed, so nothing else happens there: only kernel32 and libcef get loaded
// (ade.dll delay-loads every other dll, cmake/cef.cmake).
#include "app/app.h"
#include "app/cef_internal.h"
#include "include/cef_api_hash.h"
#include "include/cef_sandbox_win.h"
#include "include/capi/cef_app_capi.h"
#include "zc/appdirs.h"
#include "zc/harden.h"
#include "zc/pathsafe.h"
#include <windows.h>
#include <string.h>

static void* s_sandbox_info;
static cef_version_info_t s_boot_version;           // copy of the bootstrap's; size 0 = none

void* cef_sandbox_info() { return s_sandbox_info; }
const cef_version_info_t* cef_boot_version() { return s_boot_version.size ? &s_boot_version : nullptr; }

// An argument after the program path starts with --type= (how Chromium marks its subprocesses, and how the
// bootstrap tells them apart). Splits like CommandLineToArgvW without needing shell32.
static bool is_cef_subprocess(const wchar_t* cl) {
    bool first = true;
    while (*cl) {
        while (*cl == L' ' || *cl == L'\t') ++cl;
        if (!*cl) break;
        const wchar_t* arg = cl;
        bool quoted = false;
        while (*cl && (quoted || (*cl != L' ' && *cl != L'\t'))) {
            if (*cl == L'\\') {
                u32 n = 0;
                while (*cl == L'\\') { ++n; ++cl; }
                if (*cl == L'"' && (n & 1)) ++cl;       // \" is a literal quote
                continue;
            }
            if (*cl == L'"') quoted = !quoted;
            ++cl;
        }
        if (!first) {
            if (*arg == L'"') ++arg;
            if (!wcsncmp(arg, L"--type=", 7)) return true;
        }
        first = false;
    }
    return false;
}

static int run_subprocess(HINSTANCE inst) {
    // First libcef call: sets the API version and checks that libcef.dll is the build we compiled against.
    const char* hash = cef_api_hash(CEF_API_VERSION, 0);
    if (!hash || strcmp(hash, CEF_API_HASH_PLATFORM) != 0) return 1;
    cef_main_args_t args = {};
    args.instance = inst;
    const int code = cef_execute_process(&args, nullptr, s_sandbox_info);
    return code >= 0 ? code : 1;
}

int RunWinMain(HINSTANCE inst, LPWSTR, int show, void* sandbox_info, cef_version_info_t* version_info) {
    s_sandbox_info = sandbox_info;
    if (version_info && version_info->size) {
        const size_t n = version_info->size < sizeof(s_boot_version) ? version_info->size : sizeof(s_boot_version);
        memcpy(&s_boot_version, version_info, n);
        s_boot_version.size = n;
    }
    if (is_cef_subprocess(GetCommandLineW())) return run_subprocess(inst);
    // DLLs (ade.dll delay-loads nearly all) only from the exe's folder and System32, never the current directory or
    // PATH: a project folder or a PATH entry can't plant one.
    // (Not harden_dll_search: it allows System32 only, and CEF's dlls live next to the exe.)
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    // The subset of harden_process that CEF's browser process tolerates (DESIGN decision 48): no dlls with a low
    // label (written by a sandboxed process), none from a network share unless we run from one, no AppInit dlls /
    // injected hooks / Winsock LSPs. Not PREFER_SYSTEM32 (CEF ships its own d3dcompiler_47.dll and vulkan-1.dll,
    // which System32 also has) and not the process / thread DACLs (crash dumps, debuggers and helpers open the browser process).
    char dir[PATH_CAP];
    u32 flags = HARDEN_NO_LOW_LABEL_IMAGES | HARDEN_NO_EXTENSION_POINTS;
    if (exe_dir(dir, sizeof(dir)) && !path_may_be_remote(dir)) flags |= HARDEN_NO_REMOTE_IMAGES;
    harden_process(flags);
    return app_main(inst, show);
}
