#pragma once
// Inline cards at the end of the chat transcript while the active session waits for the user: a permission request
// (Allow once / Always allow / Deny, Enter / Esc while the card has focus) or an ask_user question (option buttons,
// multi-select, free text). Dev: ADE_DEMO_PERMISSION=1 / ADE_DEMO_QUESTION=1 show static demo cards in demo mode.
#include "core/types.h"
#include "imgui.h"

// Draws (or measures) the card for the session being drawn (chat_session_current) at pos. Returns its height, 0
// when there is none.
f32 prompt_cards_draw(ImVec2 pos, f32 width, bool measure);
