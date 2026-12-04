// M0 placeholders so the default layout has its regions. Each is deleted by the agent that builds the real panel.
#include "app/panel.h"
#include "imgui.h"

PANEL(draw_browser_placeholder, "Browser", DOCK_RIGHT) { ImGui::TextDisabled("CEF browser (M4)"); }
