#pragma once
// Header tasks indicator + dropdown and the floating task detail dialog (app/tasks_panel.cpp).
// Replaces the old right-sidebar Tasks tab: sits in the title bar to the left of the caption controls.
#include "imgui_internal.h"
#include "zc/types.h"

struct AgentSession;

// Draws the compact tasks button right-aligned at `right_x` in the title bar of height `th` (and the dropdown popup
// when open). Returns the new left edge `x` (to place earlier title-bar items to its left) and fills `out_rect` with
// the button's screen rect for title-bar hit testing (shell_hit_test).
f32 tasks_header_draw(f32 right_x, f32 th, ImRect* out_rect);

// Opens the floating live detail dialog for background task `id` of session `s`.
void tasks_open_detail(AgentSession* s, u32 id);
