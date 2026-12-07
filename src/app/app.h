#pragma once
// App-wide services of the GUI process (main_gui.cpp).
#include "zc/types.h"
#include "zc/wake.h"

// The GUI / --mcp-bridge entry, called by RunWinMain (cef_main.cpp) for every process that isn't a CEF subprocess.
// exe_instance: ade.exe's HINSTANCE.
int app_main(void* exe_instance, int show);
// ade.dll's module (HMODULE): our resources (fonts, ...) live here, not in ade.exe (CEF's bootstrap).
void* app_module();

void* app_hwnd();                   // the main window (HWND)
f32 app_dpi_scale();
bool app_window_active();           // the main window is the foreground window

// app_wake (any thread: a redraw soon, coalesced) and app_wake_in (UI thread: a redraw no later than timer_now() +
// seconds, the earliest request wins) come from zc/wake.h.
// Ask the main loop to close the window (after the current frame), without asking (app/quit.h asks).
void app_quit();
// Process exit (HOOK_SHUTDOWN hooks, UI thread): runs fn(user) on a thread of its own, so graceful closes that wait
// on children (agents, MCP servers) run side by side. The process ends once all of them returned or a few seconds
// after the first was started, whichever comes first; nothing is freed (the OS reclaims memory, handles and the
// children's job objects).
void app_exit_work(void (*fn)(void* user), void* user);
// The UI thread's D3D11 device / immediate context (ID3D11Device* / ID3D11DeviceContext*), for panels that render
// their own textures (browser).
void* app_d3d_device();
void* app_d3d_context();

// Dev flags (DESIGN.md §13). Paths are UTF-8; empty when not given.
struct AppArgs {
    bool ini_none;                  // --ini none: defaults, nothing saved
    char ini_path[1024];            // --ini <file>
    char data_dir[1024];            // --data-dir <dir>: sessions / projects / checkpoints + credential prefix
    char prompt[4096];              // --prompt "<text>": sent once the UI is up
    char fake_provider[1024];       // --fake-provider <recording>: replay instead of network
    bool scripted;                  // --shot / --exit-after: don't take focus
};
extern AppArgs g_args;
