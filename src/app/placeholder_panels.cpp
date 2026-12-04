// M0 placeholders so the default layout has its regions. Each is deleted by the agent that builds the real panel.
#include "app/panel.h"
#include "imgui.h"

PANEL(draw_projects_placeholder, "Projects", DOCK_LEFT) { ImGui::TextDisabled("Projects and sessions (M2)"); }
PANEL(draw_chat_placeholder, "Chat", DOCK_CENTER) { ImGui::TextDisabled("Transcript and composer (M1)"); }
PANEL(draw_browser_placeholder, "Browser", DOCK_RIGHT) { ImGui::TextDisabled("CEF browser (M4)"); }
PANEL(draw_changes_placeholder, "Changes", DOCK_RIGHT) { ImGui::TextDisabled("Edited files and diffs (M2)"); }
