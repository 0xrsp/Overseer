// Small vector icons for the Browser panel toolbar (drawn: no icon font needed).
#include "app/browser_panel.h"
#include "app/theme.h"
#include <math.h>

bool browser_icon_button(const char* id, BrowserIcon icon, bool enabled, const char* tip) {
    const f32 h = ImGui::GetFrameHeight();
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(h, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImGui::EndDisabled();
    if (tip && enabled && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ImGui::SetTooltip("%s", tip);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (enabled && (hovered || held))
        dl->AddRectFilled(a, b, ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered), ImGui::GetStyle().FrameRounding);
    ImVec4 cv = enabled ? g_pal.on_surface : g_pal.on_surface_variant;
    if (!enabled) cv.w *= 0.45f;
    const ImU32 col = ImGui::GetColorU32(cv);
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    const f32 r = h * 0.26f, t = h * 0.075f > 1.0f ? h * 0.075f : 1.0f;
    switch (icon) {
        case ICON_BACK:
        case ICON_FORWARD: {
            const f32 s = icon == ICON_BACK ? 1.0f : -1.0f;
            dl->AddLine(ImVec2(c.x + s * r, c.y), ImVec2(c.x - s * r, c.y), col, t);
            dl->AddLine(ImVec2(c.x - s * r, c.y), ImVec2(c.x - s * r * 0.15f, c.y - r * 0.8f), col, t);
            dl->AddLine(ImVec2(c.x - s * r, c.y), ImVec2(c.x - s * r * 0.15f, c.y + r * 0.8f), col, t);
            break;
        }
        case ICON_RELOAD: {
            dl->PathArcTo(c, r, -0.35f * 3.14159f, 1.45f * 3.14159f, 20);
            dl->PathStroke(col, t);
            const ImVec2 tip_pt(c.x + r * cosf(-0.35f * 3.14159f), c.y + r * sinf(-0.35f * 3.14159f));
            dl->AddTriangleFilled(ImVec2(tip_pt.x + r * 0.55f, tip_pt.y - r * 0.05f), ImVec2(tip_pt.x - r * 0.05f, tip_pt.y - r * 0.6f),
                                  ImVec2(tip_pt.x - r * 0.1f, tip_pt.y + r * 0.35f), col);
            break;
        }
        case ICON_STOP:
            dl->AddLine(ImVec2(c.x - r * 0.8f, c.y - r * 0.8f), ImVec2(c.x + r * 0.8f, c.y + r * 0.8f), col, t);
            dl->AddLine(ImVec2(c.x - r * 0.8f, c.y + r * 0.8f), ImVec2(c.x + r * 0.8f, c.y - r * 0.8f), col, t);
            break;
        case ICON_MENU:
            for (int i = -1; i <= 1; ++i) dl->AddCircleFilled(ImVec2(c.x + i * r * 0.8f, c.y), t * 1.1f, col);
            break;
    }
    return pressed && enabled;
}
