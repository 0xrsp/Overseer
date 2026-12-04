// Hover light-up (app/theme.h theme_hot): nothing draws a hover box. Hovered / pressed rows, menu items, menu bar
// entries, tree nodes and tabs fill their rect with the invisible theme_hot marker (ImGui's HeaderHovered /
// HeaderActive / TabHovered colors, ui_hot_rect for custom rows). After the frame (EndFramePre hook) this pass finds
// the marker shapes in the hovered / nav window's draw list and recolors the text and icons drawn inside them:
// on_surface_variant → on_surface, on_surface → primary. The marker itself becomes fully transparent, except where a
// selection fill belongs: ImGui draws the hover color instead of the selected one, so a hovered selected Selectable
// (ui_selectable: theme_hot_selected) gets ImGuiCol_Header back, a hovered selected tab ImGuiCol_TabSelected.
#include "app/panel.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "imgui_internal.h"

void ui_hot_rect(ImDrawList* dl, ImVec2 a, ImVec2 b) { dl->AddRectFilled(a, b, THEME_HOT_RGB | (1u << IM_COL32_A_SHIFT)); }

bool ui_selectable(const char* label, bool selected, ImGuiSelectableFlags flags, ImVec2 size) {
    if (selected) {
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, theme_hot_selected());
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, theme_hot_selected());
    }
    const bool r = ImGui::Selectable(label, selected, flags, size);
    if (selected) ImGui::PopStyleColor(2);
    return r;
}

static ImU32 rgb_of(ImVec4 c) { return ImGui::ColorConvertFloat4ToU32(c) & ~IM_COL32_A_MASK; }

static ImU32 hot_kind(ImU32 col) {     // the marker's RGB, or 0
    const ImU32 rgb = col & ~IM_COL32_A_MASK;
    return rgb == THEME_HOT_RGB || rgb == THEME_HOT_SEL_RGB ? rgb : 0;
}

// Selected tab of any tab bar that is the hovered / held item: its marker gets the selected tab color back.
static bool hovered_tab_is_selected(ImGuiContext& g) {
    const ImGuiID id = g.HoveredId ? g.HoveredId : g.ActiveId;
    if (!id) return false;
    for (int i = 0; i < g.TabBars.GetMapSize(); ++i)
        if (ImGuiTabBar* tb = g.TabBars.TryGetMapData(i))
            if (tb->SelectedTabId == id) return true;
    return false;
}

static void light_up(ImGuiContext& g, ImDrawList* dl) {
    ImVector<ImDrawVert>& v = dl->VtxBuffer;
    const ImU32 dim = rgb_of(g_pal.on_surface_variant), ink = rgb_of(g_pal.on_surface);
    const ImU32 dim_to = ink, ink_to = rgb_of(g_pal.primary);
    const ImU32 tab_sel = ImGui::ColorConvertFloat4ToU32(g.Style.Colors[ImGuiCol_TabSelected]);
    const ImU32 row_sel = ImGui::ColorConvertFloat4ToU32(g.Style.Colors[ImGuiCol_Header]);
    const bool keep_tab = hovered_tab_is_selected(g);
    const f32 slack = g.FontSize * 0.25f;
    for (int i = 0; i < v.Size;) {
        const ImU32 kind = hot_kind(v[i].col);
        if (!kind) {
            ++i;
            continue;
        }
        // One marker shape: consecutive marker vertices (a rect, or a rounded fill with its fringe).
        ImRect bb(v[i].pos, v[i].pos);
        const int start = i;
        for (; i < v.Size && hot_kind(v[i].col) == kind; ++i) bb.Add(v[i].pos);
        const ImU32 fill = kind == THEME_HOT_SEL_RGB ? row_sel : keep_tab ? tab_sel : 0;
        for (int k = start; k < i; ++k) v[k].col = (v[k].col & IM_COL32_A_MASK) ? fill : fill & ~IM_COL32_A_MASK;
        bb.Expand(ImVec2(0.0f, slack));
        for (int k = i; k < v.Size; ++k) {
            ImDrawVert& d = v[k];
            if (!bb.Contains(d.pos)) continue;
            const ImU32 rgb = d.col & ~IM_COL32_A_MASK, a = d.col & IM_COL32_A_MASK;
            if (rgb == dim) d.col = dim_to | a;
            else if (rgb == ink) d.col = ink_to | a;
        }
    }
}

static void hover_pass(ImGuiContext* ctx, ImGuiContextHook*) {
    ImGuiContext& g = *ctx;
    ImGuiWindow* hw = g.HoveredWindow;
    if (hw && hw->Active) light_up(g, hw->DrawList);
    ImGuiWindow* nw = g.NavWindow;
    if (nw && nw != hw && nw->Active && g.NavCursorVisible) light_up(g, nw->DrawList);
}

APP_HOOK(hover_light_up_init, HOOK_INIT) {
    ImGuiContextHook h;
    h.Type = ImGuiContextHookType_EndFramePre;
    h.Callback = hover_pass;
    ImGui::AddContextHook(ImGui::GetCurrentContext(), &h);
}
