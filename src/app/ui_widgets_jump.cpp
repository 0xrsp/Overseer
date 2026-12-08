// Jump to a form row (app/ui_widgets.h, ui_jump_*): the command palette arms a label, the window drawing that row
// scrolls it into view and flashes it.
#include "app/md_flow.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "zc/wake.h"
#include "imgui_internal.h"
#include <string.h>

namespace {

constexpr f64 JUMP_FIND = 1.0;          // the row has to show up within this long after arming
constexpr f64 JUMP_HOLD = 0.9, JUMP_FADE = 0.8;

struct JumpState {
    char label[160];
    f64 armed_at;
    f64 found_at;                       // < 0 until the row was drawn
    i32 found_frame;
    bool scope;
};

}  // namespace

static JumpState s_jump = { {}, 0.0, -1.0, 0, false };

void ui_jump_arm(const char* label) {
    str_copy(s_jump.label, sizeof(s_jump.label), label ? label : "");
    s_jump.armed_at = ImGui::GetTime();
    s_jump.found_at = -1.0;
}

void ui_jump_scope(bool on) {
    s_jump.scope = on;
    if (!on || !s_jump.label[0]) return;
    const f64 now = ImGui::GetTime();
    const bool lost = s_jump.found_at < 0.0 && now - s_jump.armed_at > JUMP_FIND;
    const bool done = s_jump.found_at >= 0.0 && now - s_jump.found_at >= JUMP_HOLD + JUMP_FADE;
    if (lost || done) s_jump.label[0] = 0;
}

// Label text up to a "##id" suffix equals the armed one.
static bool label_is(const char* label) {
    const char* id = strstr(label, "##");
    const size_t n = id ? (size_t)(id - label) : strlen(label);
    return n == strlen(s_jump.label) && !memcmp(label, s_jump.label, n);
}

void ui_jump_check(const char* label, f32 y0, f32 y1) {
    if (!s_jump.scope || !s_jump.label[0] || !label || !label_is(label)) return;
    const f64 now = ImGui::GetTime();
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    if (s_jump.found_at < 0.0) {
        s_jump.found_at = now;
        s_jump.found_frame = ImGui::GetFrameCount();
    }
    // Asked again for a few frames: a window that just opened has no scroll range yet, so the first request is
    // clamped to the top.
    if (ImGui::GetFrameCount() - s_jump.found_frame < 4) ImGui::SetScrollFromPosY(y0 - w->Pos.y, 0.3f);
    const f64 age = now - s_jump.found_at;
    if (age >= JUMP_HOLD + JUMP_FADE) {
        s_jump.label[0] = 0;
        return;
    }
    const f32 alpha = age < JUMP_HOLD ? 1.0f : 1.0f - (f32)((age - JUMP_HOLD) / JUMP_FADE);
    const f32 pad = ImGui::GetStyle().ItemSpacing.x * 0.5f;
    const f32 grow = ImGui::GetStyle().ItemSpacing.y * 0.5f;
    w->DrawList->AddRectFilled(ImVec2(w->WorkRect.Min.x - pad, y0 - grow), ImVec2(w->WorkRect.Max.x + pad, y1 + grow),
                               col32(g_pal.primary, 0.18f * alpha), ImGui::GetStyle().FrameRounding);
    app_wake_in(1.0 / 60.0);
}

void ui_separator_text(const char* label) {
    ImGui::SeparatorText(label);
    ui_jump_check(label, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().y);
}
