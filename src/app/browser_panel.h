#pragma once
// Browser panel pieces (browser_panel*.cpp).
#include "core/types.h"
#include "imgui.h"

enum BrowserIcon : u8 { BICON_BACK, BICON_FORWARD, BICON_RELOAD, BICON_STOP, BICON_MENU };
// Square frame-height button with a drawn icon. Returns true when clicked (and enabled).
bool browser_icon_button(const char* id, BrowserIcon icon, bool enabled, const char* tip);
