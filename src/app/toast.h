#pragma once
// In-app toast (DESIGN §12): one line at the bottom center of the main window, optionally with an Undo button, gone
// after a few seconds (the timer pauses while the mouse is over it) or when closed. One at a time: a new toast
// replaces the shown one, and its undo is dropped. Ctrl+Z (outside text fields) also runs the undo while it is up.
// UI thread only; drawn by a HOOK_FRAME hook (app/toast.cpp).
#include "core/types.h"

constexpr u32 TOAST_DATA_CAP = 512;

// `undo` (optional) runs once on the UI thread with a copy of `data` (at most TOAST_DATA_CAP bytes; larger data
// shows the toast without the Undo button).
void toast_show(const char* text, void (*undo)(const void* data), const void* data = nullptr, u32 size = 0);
void toast_dismiss();
