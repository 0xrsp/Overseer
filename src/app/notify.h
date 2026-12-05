#pragma once
// Notifications (DESIGN §12): when an open session finishes a turn or starts waiting for a permission / an answer,
// the session is marked until the user looks at it, and the taskbar button flashes (FlashWindowEx, until the window
// is focused) when the main window isn't active. Runs as a HOOK_FRAME hook (app/notify.cpp).
struct AgentSession;

// Marked: something happened in the session since the user last had it on screen.
bool notify_attention(const AgentSession* s);
// Flashes the taskbar button until the window comes to the foreground. [UI]
void notify_flash();
