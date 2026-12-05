#pragma once
// Closing and quitting (DESIGN §12 Window). The window's X (also Alt+F4, the taskbar's Close) quits, or with
// Settings → General "Close to tray" hides the window behind a notification-area icon while agents keep running.
// Quitting (File → Exit, the tray menu's Quit, the X without the setting) asks first while agents are still running:
// quitting stops their turns and drops queued messages.
#include "core/types.h"

// UI thread, WM_CLOSE: to the tray or quit_request, per g_config.close_to_tray.
void quit_close_window();
// UI thread: quits at once when no agent runs; otherwise shows and focuses the window and asks.
void quit_request();
// UI thread, from the window procedure: tray icon callbacks, Explorer restarts, a second launch's "show yourself"
// (single_instance.h). True when handled.
bool quit_wnd_msg(void* hwnd, u32 msg, u64 wp, i64 lp);
