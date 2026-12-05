#pragma once
// Self-update via libextupdate (GitHub releases of 0xrsp/Overseer).
// Lifecycle (main_gui.cpp, main browser process only — never CEF subprocesses or --mcp-bridge):
//   update_init()      before instance_claim(): finishes / applies earlier updates, waits for old PID on relaunch.
//                      Returns false when a pending update was applied and relaunched (caller returns 0 immediately).
//   update_shutdown()  last thing in app_main, after HOOK_SHUTDOWN (CEF, browser and agents are gone).
#include "zc/types.h"

bool update_init();
void update_shutdown();

// Product version from Overseer.dll's VERSIONINFO resource (e.g. "0.5.0", or "unknown").
const char* update_app_version();

// Interactive check (Help -> Check for updates..., Settings -> About / General): ignores skip_tag and shows status.
void update_check_manual();
// Updates persisted skip_update_tag and notifies libextupdate at runtime (null or "" clears it).
void update_set_skip_tag(const char* tag);

// Inline button + status for Settings -> About / General.
void update_draw_inline_controls();

// Coordination with app/quit.cpp: "Restart now" schedules EXTUP_APPLY_AT_EXIT_RELAUNCH and calls quit_request().
// If the user cancels the "agents still running" confirmation, restore the previous schedule.
bool update_relaunch_pending();
void update_cancel_relaunch();
