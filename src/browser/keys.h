#pragma once
// Key names for the agent's browser_press / browser_type tools → CDP Input.dispatchKeyEvent (pure). US layout.
//
//   "Enter", "Tab", "Shift+Tab", "Escape", "ArrowDown", "PageUp", "F5", "Ctrl+A", "Control+Shift+ArrowLeft",
//   "a", "A", "1", "+", "Ctrl++", "é"
//
// Names are case-insensitive ("enter", "esc", "Up", "Del" and "Return" are accepted too); single characters are
// taken as they are. Modifiers: Ctrl / Control, Shift, Alt / Option, Meta / Cmd / Command / Win.
#include "core/vec.h"

enum CdpModifier : u8 { CDP_MOD_ALT = 1, CDP_MOD_CTRL = 2, CDP_MOD_META = 4, CDP_MOD_SHIFT = 8 };

struct CdpKey {
    char key[24];       // DOM KeyboardEvent.key: "Enter", "a", "A", "!"
    char code[24];      // DOM KeyboardEvent.code: "Enter", "KeyA", "Digit1" ("" when unknown)
    char text[8];       // inserted text ("" = none: named keys without text, any Ctrl / Alt / Meta combo)
    u32 key_code;       // windowsVirtualKeyCode (0 when unknown)
    u8 modifiers;       // CdpModifier bits
};

// False when a part of the combination isn't a known key / modifier, or it has no key at all.
bool cdp_key_parse(const char* combo, CdpKey* out);

// Input.dispatchKeyEvent params (a JSON object) for the key's down event ("keyDown" when it inserts text, else
// "rawKeyDown") or its "keyUp" event. Replaces `out` (NUL-terminated).
void cdp_key_event_params(const CdpKey* k, bool down, Vec<char>* out);
