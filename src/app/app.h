#pragma once
// App-wide services of the GUI process (main_gui.cpp).
#include "core/types.h"

// The GUI / --mcp-bridge entry, called by RunWinMain (cef_main.cpp) for every process that isn't a CEF subprocess.
// exe_instance: ade.exe's HINSTANCE.
int app_main(void* exe_instance, int show);
// ade.dll's module (HMODULE): our resources (fonts, ...) live here, not in ade.exe (CEF's bootstrap).
void* app_module();

void* app_hwnd();                   // the main window (HWND)
f32 app_dpi_scale();
bool app_window_active();           // the main window is the foreground window

// Thread-safe: wake the UI loop for a redraw (coalesced: many calls → one PostMessage until the next frame).
void app_wake();
// UI thread: redraw no later than timer_now() + seconds. The earliest request wins.
void app_wake_in(f64 seconds);
// Ask the main loop to close the window (after the current frame), without asking (app/quit.h asks).
void app_quit();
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
