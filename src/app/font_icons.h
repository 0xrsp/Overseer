#pragma once
// Custom vector icon glyphs (app/icons.h) missing from Segoe Fluent Icons / Segoe MDL2 Assets, rasterized on demand
// into ImGui's dynamic font atlas with the same metrics and offsets as the merged system icon font.
#include "zc/types.h"
#include "imgui.h"

void font_icons_add(f32 ref_size, const ImFontConfig* icon_cfg);
