// ade-cef.exe: CEF subprocess (renderer, GPU, network, utility). The GUI points browser_subprocess_path here so
// these processes never load the GUI exe. No handlers: renderers run with CEF defaults (no JS bindings).
#include <windows.h>
#include <string.h>
#include "include/cef_api_hash.h"
#include "include/capi/cef_app_capi.h"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    // Configures the API version (must come first) and checks that libcef.dll is the build we compiled against.
    const char* hash = cef_api_hash(CEF_API_VERSION, 0);
    if (!hash || strcmp(hash, CEF_API_HASH_PLATFORM) != 0) return 1;
    cef_main_args_t args = {};
    args.instance = inst;
    const int code = cef_execute_process(&args, nullptr, nullptr);
    return code >= 0 ? code : 1;    // < 0: started without --type (not a subprocess)
}
