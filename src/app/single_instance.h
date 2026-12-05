#pragma once
// One GUI process per data folder, plus one dev build (paths_dev_build: own browser profile and slot). CEF allows
// one process per browser cache, and two apps writing the same sessions and settings would overwrite each other.

// Call once paths are set, before any window or state. False: another Overseer owns this data folder; its window
// was brought to the front and this process should exit.
bool instance_claim();
// Publish the main window for later launches to activate (nullptr while shutting down: they wait for this process
// to finish instead).
void instance_set_window(void* hwnd);
// Bring a window to the front, restoring it when minimized. A window hidden in the tray (app/quit.h) is asked to
// show itself with instance_show_message.
void instance_activate(void* hwnd);
// Registered window message: "show your window" from a later launch to an Overseer hidden in the tray.
unsigned instance_show_message();
