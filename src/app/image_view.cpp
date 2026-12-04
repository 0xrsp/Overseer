// Image previews (app/image_preview.h): drawing a decoded image and the full-window viewer (click a thumbnail;
// a click anywhere or Esc closes it).
#include "app/image_preview.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "core/vec.h"
#include <stdio.h>
#include <string.h>

ImVec2 image_fit(u32 w, u32 h, f32 max_w, f32 max_h) {
    if (!w || !h || max_w <= 0.0f || max_h <= 0.0f) return ImVec2(0, 0);
    f32 k = max_w / (f32)w;
    if (max_h / (f32)h < k) k = max_h / (f32)h;
    if (k > 1.0f) k = 1.0f;
    f32 dw = px((f32)w * k), dh = px((f32)h * k);
    return ImVec2(dw < 1.0f ? 1.0f : dw, dh < 1.0f ? 1.0f : dh);
}

void image_draw(ImDrawList* dl, ImageTex t, ImVec2 a, ImVec2 b, f32 rounding) {
    if (t.srv) {
        dl->AddImageRounded((ImTextureID)(intptr_t)t.srv, a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding);
        return;
    }
    dl->AddRectFilled(a, b, col32(g_pal.container), rounding);
    const f32 s = (b.y - a.y) * 0.4f < ImGui::GetFontSize() * 1.5f ? (b.y - a.y) * 0.4f : ImGui::GetFontSize() * 1.5f;
    if (s >= 6.0f)
        ui_icon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), ICON_IMAGE, s, col32(g_pal.on_surface_variant, t.failed ? 0.4f : 0.7f));
}

// ---- viewer ----------------------------------------------------------------------------------------------

static Vec<char> s_b64;             // own copy while open
static char s_name[160];
static bool s_open, s_opening;

void image_viewer_open(const char* b64, const char* name) {
    if (!b64 || !b64[0]) return;
    const u32 n = (u32)strlen(b64);
    s_b64.count = 0;
    if (!vec_reserve(&s_b64, n + 1)) return;
    memcpy(s_b64.data, b64, n + 1);
    s_b64.count = n + 1;
    str_copy(s_name, sizeof(s_name), name ? name : "");
    s_open = s_opening = true;
}

static void viewer_close() {
    s_open = false;
    vec_free(&s_b64);
}

APP_HOOK(image_viewer_frame, HOOK_FRAME) {
    if (!s_open) return;
    if (s_opening) {
        ImGui::OpenPopup("##image_viewer");
        s_opening = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.0f, 0.0f, 0.0f, 0.9f));      // a modal draws PopupBg
    ImGui::PushStyleColor(ImGuiCol_ModalWindowDimBg, ImVec4(0, 0, 0, 0));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoScrollWithMouse;
    const bool shown = ImGui::BeginPopupModal("##image_viewer", nullptr, flags);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    if (!shown) {
        viewer_close();
        return;
    }
    const f32 fs = ImGui::GetFontSize();
    const f32 caption_h = fs * 2.5f;
    const f32 margin = fs * 2.0f;
    const ImVec2 area(vp->Size.x - 2 * margin, vp->Size.y - 2 * margin - caption_h);
    ImageTex t = image_tex(s_b64.data, 0.0f);            // the size: known once any decode of it finished
    const ImVec2 sz = t.w ? image_fit(t.w, t.h, area.x, area.y) : ImVec2(fs * 6, fs * 6);
    t = image_tex(s_b64.data, sz.x > sz.y ? sz.x : sz.y);
    const ImVec2 a(px(vp->Pos.x + (vp->Size.x - sz.x) * 0.5f), px(vp->Pos.y + margin + (area.y - sz.y) * 0.5f));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    image_draw(dl, t, a, ImVec2(a.x + sz.x, a.y + sz.y), 0.0f);

    char caption[220];
    if (t.w) snprintf(caption, sizeof(caption), "%s   %u \xC3\x97 %u", s_name, t.w, t.h);
    else snprintf(caption, sizeof(caption), "%s", t.failed ? "Can't show this image." : s_name);
    const f32 cw = ImGui::CalcTextSize(caption).x;
    dl->AddText(ImVec2(px(vp->Pos.x + (vp->Size.x - cw) * 0.5f), px(a.y + sz.y + fs)), IM_COL32(235, 235, 235, 255), caption);

    if (ImGui::IsKeyPressed(ImGuiKey_Escape) || (ImGui::IsWindowHovered() && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
                                                                               ImGui::IsMouseClicked(ImGuiMouseButton_Right)))) {
        ImGui::CloseCurrentPopup();
        viewer_close();
    }
    ImGui::EndPopup();
}

APP_HOOK(image_viewer_shutdown, HOOK_SHUTDOWN) { vec_free(&s_b64); }
