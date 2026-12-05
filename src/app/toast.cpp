// In-app toast (app/toast.h): a borderless window at the bottom center of the main viewport, kept in front.
#include "app/toast.h"
#include "app/app.h"
#include "app/icons.h"
#include "app/panel.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "core/timer.h"
#include "imgui_internal.h"
#include <string.h>

static constexpr f64 TOAST_SECONDS = 4.0;
static constexpr f64 TOAST_UNDO_SECONDS = 8.0;     // longer when there is something to undo

namespace {
struct Toast {
    bool shown;
    char text[256];
    void (*undo)(const void* data);
    u8 data[TOAST_DATA_CAP];
    f64 until;
};
}  // namespace

static Toast s_toast;

void toast_show(const char* text, void (*undo)(const void* data), const void* data, u32 size) {
    s_toast = {};
    s_toast.shown = true;
    str_copy(s_toast.text, sizeof(s_toast.text), text ? text : "");
    if (undo && size <= TOAST_DATA_CAP) {
        s_toast.undo = undo;
        if (data && size) memcpy(s_toast.data, data, size);
    }
    s_toast.until = timer_now() + (s_toast.undo ? TOAST_UNDO_SECONDS : TOAST_SECONDS);
    app_wake_in(s_toast.until - timer_now());
}

void toast_dismiss() { s_toast.shown = false; }

static void run_undo() {
    void (*fn)(const void*) = s_toast.undo;
    s_toast.shown = false;
    s_toast.undo = nullptr;
    if (fn) fn(s_toast.data);       // may show a new toast: s_toast is not touched after this
}

APP_HOOK(toast_frame, HOOK_FRAME) {
    if (!s_toast.shown) return;
    const f64 now = timer_now();
    if (now >= s_toast.until) {
        s_toast.shown = false;
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (s_toast.undo && io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        run_undo();
        return;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const f32 fs = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y - fs * 1.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(vp->WorkSize.x * 0.8f, FLT_MAX));
    const ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, g_pal.container_high);
    ImGui::PushStyleColor(ImGuiCol_Border, g_pal.outline);      // the strong outline: stands out from the cards behind it
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, ImGui::GetStyle().FrameRounding * 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fs * 1.0f, fs * 0.45f));
    bool close = false, undo = false;
    if (ImGui::Begin("##toast", nullptr, wf)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(s_toast.text);
        if (s_toast.undo) {
            ImGui::SameLine(0.0f, fs * 1.2f);
            undo = ui_button("Undo", UI_BTN_TEXT);
            ui_item_tooltip("Ctrl+Z");
        }
        ImGui::SameLine(0.0f, fs * 0.4f);
        close = ui_icon_button("##toast_close", ICON_CLOSE, "Dismiss");
        // Held while the mouse is over it, then a few more seconds after it leaves.
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem | ImGuiHoveredFlags_ChildWindows)) {
            s_toast.until = now + (s_toast.undo ? TOAST_UNDO_SECONDS : TOAST_SECONDS) * 0.5;
            app_wake_in(s_toast.until - now);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);
    if (undo) run_undo();
    else if (close) s_toast.shown = false;
}
