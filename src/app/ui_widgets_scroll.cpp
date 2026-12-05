// Overlay scrollbars for every ImGui window (app/ui_widgets.h). The style's ScrollbarSize is 0 (theme.cpp), so
// ImGui reserves no gutter and draws no bar of its own; two context hooks add a thin bar on top of the content:
//   NewFramePost  hit test against last frame's windows: hovering a bar claims HoveredId (items under it don't
//                 light up), a click claims ActiveId (the drag is ours, not the content's) and seeks / drags.
//   EndFramePre   draws the visible bars into each window's draw list, faded by ui_scroll_fade.
// A bar shows while the mouse is over its window (or a child of it), while it is wheeled or dragged, and fades out
// a second later. Windows with ImGuiWindowFlags_NoScrollbar, or whose content fits, get none. A child window without
// padding of its own (lists whose rows reach its edges) gets its vertical bar in the parent's padding next to it
// when there is room, so the bar never covers the rows' trailing buttons.
#include "app/app.h"
#include "app/panel.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/timer.h"
#include "imgui_internal.h"
#include <math.h>

namespace {
struct FadeSlot {
    ImGuiID id;
    f64 active_at;          // last time the area was hovered / scrolled
    i32 frame;              // last frame it was asked about (slot reuse)
};
struct RailDrag {
    ImGuiID window;         // 0 = none
    ImGuiAxis axis;
    f32 grab;               // mouse offset from the thumb start
};
struct Rail {
    ImRect track;           // where the thumb moves; across the axis: the hit area
    ImRect thumb;
    ImRect clip;            // drawing clip
    f32 len;                // thumb length along the axis
    f32 edge;               // across the axis: the bar's outer edge
    f32 max_th;             // widest the bar may be drawn
};
}  // namespace

static constexpr f64 FADE_HOLD = 0.9;      // fully visible this long after the last activity
static constexpr f64 FADE_OUT = 0.3;       // then fades out over this
static FadeSlot s_fade[96];
static RailDrag s_drag;
static ImGuiID s_rail_hover_window;
static ImGuiAxis s_rail_hover_axis;

static f32 S(f32 v) { return floorf(v * theme_scale() + 0.5f); }

static FadeSlot* fade_slot(ImGuiID id) {
    FadeSlot* oldest = &s_fade[0];
    for (FadeSlot& s : s_fade) {
        if (s.id == id) return &s;
        if (s.frame < oldest->frame) oldest = &s;
    }
    *oldest = { id, -1e9, 0 };
    return oldest;
}

f32 ui_scroll_fade(ImGuiID id, bool active) {
    FadeSlot* s = fade_slot(id);
    s->frame = ImGui::GetFrameCount();
    const f64 now = timer_now();
    if (active) s->active_at = now;
    const f64 t = now - s->active_at;
    if (t < FADE_HOLD) {
        app_wake_in(FADE_HOLD - t + 0.001);
        return 1.0f;
    }
    if (t < FADE_HOLD + FADE_OUT) {
        app_wake_in(1.0 / 60.0);
        return (f32)(1.0 - (t - FADE_HOLD) / FADE_OUT);
    }
    return 0.0f;
}

f32 ui_scrollbar_thickness(bool wide) { return wide ? S(8.0f) : S(4.0f); }

// ---- geometry --------------------------------------------------------------------------------------------

// this_frame: during / after the frame's submission (Active) vs. before it (WasActive: last frame's windows).
static bool has_bar(const ImGuiWindow* w, ImGuiAxis axis, bool this_frame) {
    if (!(this_frame ? w->Active : w->WasActive) || w->Hidden || w->Collapsed || w->IsFallbackWindow) return false;
    if (w->Flags & ImGuiWindowFlags_Tooltip) return false;
    const bool bar = axis == ImGuiAxis_Y ? w->ScrollbarY : w->ScrollbarX;
    return bar && w->ScrollMax[axis] >= 1.0f && w->InnerRect.GetWidth() > S(24.0f) && w->InnerRect.GetHeight() > S(24.0f);
}

static ImGuiID rail_id(const ImGuiWindow* w, ImGuiAxis axis) {
    const int a = (int)axis;
    return ImHashData(&a, sizeof(a), ImHashStr("##overlay_sb", 0, w->ID));
}

// Room right of a padding-less child window, inside its parent (the parent's padding); 0 = draw inside. The thin
// bar plus a pixel each side is enough (rail_of centers it in a narrow gap): asking for the full margins made an
// 8 px panel padding (Projects list) miss by a rounding pixel at some DPI / zoom, putting the bar over the rows.
static f32 outside_room(const ImGuiWindow* w) {
    const ImGuiWindow* p = w->ParentWindow;
    if (!p || !(w->Flags & ImGuiWindowFlags_ChildWindow) || (w->Flags & ImGuiWindowFlags_Popup)) return 0.0f;
    const f32 need = ui_scrollbar_thickness(false) + 2.0f;
    if (w->WindowPadding.x >= need) return 0.0f;
    const f32 room = floorf(p->InnerRect.Max.x - p->WindowBorderSize - w->Pos.x - w->Size.x);
    return room >= need && room < S(40.0f) ? room : 0.0f;
}

static Rail rail_of(const ImGuiWindow* w, ImGuiAxis axis, bool this_frame) {
    const ImRect in = w->InnerRect;
    const f32 hit = S(12.0f), m = S(2.0f);
    const f32 ends = w->WindowRounding * 0.5f > m ? w->WindowRounding * 0.5f : m;
    Rail r;
    r.clip = w->InnerClipRect;
    r.max_th = ui_scrollbar_thickness(true);
    if (axis == ImGuiAxis_Y) {
        const f32 other = has_bar(w, ImGuiAxis_X, this_frame) ? ui_scrollbar_thickness(false) + m : 0.0f;
        const f32 room = outside_room(w);
        if (room > 0.0f) {          // in the parent's padding, right of the child
            const f32 x0 = w->Pos.x + w->Size.x;
            r.track = ImRect(x0, in.Min.y + m, x0 + room, in.Max.y - m - other);
            r.edge = x0 + room - (room >= r.max_th + 2.0f * m ? m : floorf((room - ui_scrollbar_thickness(false)) * 0.5f));
            if (r.max_th > r.edge - x0) r.max_th = r.edge - x0;
            r.clip = ImRect(x0, w->InnerClipRect.Min.y, x0 + room, w->InnerClipRect.Max.y);
            r.clip.ClipWithFull(w->ParentWindow->InnerClipRect);
        } else {
            r.track = ImRect(in.Max.x - hit, in.Min.y + ends, in.Max.x, in.Max.y - ends - other);
            r.edge = in.Max.x - m;
        }
    } else {
        r.track = ImRect(in.Min.x + ends, in.Max.y - hit, in.Max.x - ends - S(10.0f), in.Max.y);
        r.edge = in.Max.y - m;
    }
    const f32 track_len = r.track.GetSize()[axis];
    const f32 visible = in.GetSize()[axis], total = visible + w->ScrollMax[axis];
    f32 len = total > 0.0f ? track_len * visible / total : track_len;
    const f32 min_len = S(28.0f) < track_len ? S(28.0f) : track_len;
    if (len < min_len) len = min_len;
    const f32 frac = w->ScrollMax[axis] > 0.0f ? ImSaturate(w->Scroll[axis] / w->ScrollMax[axis]) : 0.0f;
    const f32 at = r.track.Min[axis] + (track_len - len) * frac;
    r.thumb = r.track;
    r.thumb.Min[axis] = at;
    r.thumb.Max[axis] = at + len;
    r.len = len;
    return r;
}

static void drag_to(ImGuiWindow* w, ImGuiAxis axis, f32 mouse, f32 grab) {
    const Rail r = rail_of(w, axis, false);
    const f32 range = r.track.GetSize()[axis] - r.len;
    const f32 frac = range > 0.0f ? ImSaturate((mouse - grab - r.track.Min[axis]) / range) : 0.0f;
    if (axis == ImGuiAxis_Y) ImGui::SetScrollY(w, floorf(frac * w->ScrollMax.y + 0.5f));
    else ImGui::SetScrollX(w, floorf(frac * w->ScrollMax.x + 0.5f));
}

// ---- input (before any window is submitted) ----------------------------------------------------------------

// Hovering / clicking the bar of `w` at the mouse, if there is one. True when the mouse is on it.
static bool try_rail(ImGuiContext& g, ImGuiWindow* w, ImVec2 mouse) {
    for (int a = ImGuiAxis_Y; a >= ImGuiAxis_X; --a) {
        const ImGuiAxis axis = (ImGuiAxis)a;
        if (!has_bar(w, axis, false)) continue;
        const Rail r = rail_of(w, axis, false);
        if (!r.track.Contains(mouse) || !r.clip.Contains(mouse)) continue;
        const ImGuiID id = rail_id(w, axis);
        g.HoveredId = id;
        s_rail_hover_window = w->ID;
        s_rail_hover_axis = axis;
        if (g.IO.MouseClicked[0]) {
            ImGui::SetActiveID(id, w);
            const f32 m = mouse[axis];
            const bool on_thumb = m >= r.thumb.Min[axis] && m < r.thumb.Max[axis];
            s_drag = { w->ID, axis, on_thumb ? m - r.thumb.Min[axis] : r.len * 0.5f };
            drag_to(w, axis, m, s_drag.grab);
        }
        return true;
    }
    return false;
}

static void overlay_input(ImGuiContext* ctx, ImGuiContextHook*) {
    ImGuiContext& g = *ctx;
    const ImVec2 mouse = g.IO.MousePos;
    s_rail_hover_window = 0;
    if (s_drag.window) {
        ImGuiWindow* w = ImGui::FindWindowByID(s_drag.window);
        const ImGuiID id = w ? rail_id(w, s_drag.axis) : 0;
        if (!w || !w->WasActive || !g.IO.MouseDown[0] || g.ActiveId != id) {
            if (id && g.ActiveId == id) ImGui::ClearActiveID();
            s_drag = {};
        } else {
            ImGui::KeepAliveID(id);
            g.HoveredId = id;
            drag_to(w, s_drag.axis, mouse[s_drag.axis], s_drag.grab);
            s_rail_hover_window = w->ID;
            s_rail_hover_axis = s_drag.axis;
        }
        return;
    }
    if (g.ActiveId != 0 || !ImGui::IsMousePosValid(&mouse)) return;
    // Innermost first: the hovered window (and bars its children keep in its padding), then its parents.
    for (ImGuiWindow* w = g.HoveredWindow; w; w = (w->Flags & ImGuiWindowFlags_ChildWindow) && !(w->Flags & ImGuiWindowFlags_Popup) ? w->ParentWindow : nullptr) {
        for (ImGuiWindow* c : w->DC.ChildWindows)
            if (outside_room(c) > 0.0f && try_rail(g, c, mouse)) return;
        if (try_rail(g, w, mouse)) return;
    }
}

// ---- drawing (after every window was submitted) ----------------------------------------------------------------

static void overlay_draw(ImGuiContext* ctx, ImGuiContextHook*) {
    ImGuiContext& g = *ctx;
    const ImVec4* cols = g.Style.Colors;
    for (ImGuiWindow* w : g.Windows) {
        const bool bar_y = has_bar(w, ImGuiAxis_Y, true), bar_x = has_bar(w, ImGuiAxis_X, true);
        if (!bar_y && !bar_x) continue;
        const ImRect inner = w->InnerClipRect;
        if (inner.Min.x >= inner.Max.x || inner.Min.y >= inner.Max.y) continue;
        const bool hovered = g.HoveredWindow && ImGui::IsWindowChildOf(g.HoveredWindow, w, false, false) &&
                             w->OuterRectClipped.Contains(g.IO.MousePos);
        const bool wheeled = g.WheelingWindow && ImGui::IsWindowChildOf(g.WheelingWindow, w, false, false);
        const bool dragged = s_drag.window == w->ID;
        const f32 alpha = ui_scroll_fade(w->ID, hovered || wheeled || dragged || s_rail_hover_window == w->ID);
        if (alpha <= 0.0f) continue;
        ImDrawList* dl = w->DrawList;
        for (int a = ImGuiAxis_X; a <= ImGuiAxis_Y; ++a) {
            const ImGuiAxis axis = (ImGuiAxis)a;
            if (!(axis == ImGuiAxis_Y ? bar_y : bar_x)) continue;
            const bool held = dragged && s_drag.axis == axis;
            const bool on_rail = held || (s_rail_hover_window == w->ID && s_rail_hover_axis == axis);
            const Rail r = rail_of(w, axis, true);
            f32 th = ui_scrollbar_thickness(on_rail);
            if (th > r.max_th) th = r.max_th;
            ImRect bar = r.thumb, track = r.track;
            const int cross = axis ^ 1;
            bar.Max[cross] = track.Max[cross] = r.edge;
            bar.Min[cross] = track.Min[cross] = r.edge - th;
            dl->PushClipRect(r.clip.Min, r.clip.Max, false);
            if (on_rail) {
                ImVec4 tc = cols[ImGuiCol_ScrollbarGrab];
                tc.w *= 0.35f * alpha;
                dl->AddRectFilled(track.Min, track.Max, ImGui::ColorConvertFloat4ToU32(tc), th * 0.5f);
            }
            ImVec4 c = cols[held ? ImGuiCol_ScrollbarGrabActive : on_rail ? ImGuiCol_ScrollbarGrabHovered : ImGuiCol_ScrollbarGrab];
            c.w *= alpha;
            dl->AddRectFilled(bar.Min, bar.Max, ImGui::ColorConvertFloat4ToU32(c), th * 0.5f);
            dl->PopClipRect();
        }
    }
}

APP_HOOK(overlay_scrollbars_init, HOOK_INIT) {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    ImGuiContextHook input;
    input.Type = ImGuiContextHookType_NewFramePost;
    input.Callback = overlay_input;
    ImGui::AddContextHook(ctx, &input);
    ImGuiContextHook draw;
    draw.Type = ImGuiContextHookType_EndFramePre;
    draw.Callback = overlay_draw;
    ImGui::AddContextHook(ctx, &draw);
}
