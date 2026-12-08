// Material controls (app/ui_widgets.h): button kinds, icon buttons, navigation rows, section headers and the
// frameless "chip" combo used by the composer. Colors come from g_pal; sizes from the current font.
#include "app/icons.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "imgui_internal.h"
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>

static ImU32 u32_of(ImVec4 c, f32 a = 1.0f) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * a)); }
static ImVec4 with_alpha(ImVec4 c, f32 a) { return ImVec4(c.x, c.y, c.z, a); }

bool ui_button(const char* label, u8 kind, ImVec2 size) {
    if (kind == UI_BTN_TONAL) return ImGui::Button(label, size);
    ImVec4 bg, hov, act, fg;
    switch (kind) {
        case UI_BTN_FILLED:
            bg = g_pal.primary;
            hov = theme_mix(g_pal.primary, g_pal.on_primary, 0.10f);
            act = theme_mix(g_pal.primary, g_pal.on_primary, 0.18f);
            fg = g_pal.on_primary;
            break;
        case UI_BTN_TEXT:       // a link: no box, underlined while hovered
            bg = hov = act = ImVec4(0, 0, 0, 0);
            fg = g_pal.primary;
            break;
        default:        // UI_BTN_DANGER
            bg = theme_mix(g_pal.container, g_pal.error, theme_is_dark() ? 0.16f : 0.10f);
            hov = theme_mix(g_pal.container, g_pal.error, theme_is_dark() ? 0.24f : 0.16f);
            act = theme_mix(g_pal.container, g_pal.error, theme_is_dark() ? 0.32f : 0.22f);
            fg = g_pal.error;
            break;
    }
    ImGui::PushStyleColor(ImGuiCol_Button, bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hov);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, act);
    ImGui::PushStyleColor(ImGuiCol_Text, fg);
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    if (kind == UI_BTN_TEXT && ImGui::IsItemHovered()) {
        const ImGuiStyle& st = ImGui::GetStyle();
        const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        const ImVec2 ts = ImGui::CalcTextSize(label, nullptr, true);
        const f32 x = a.x + floorf((b.x - a.x - ts.x) * st.ButtonTextAlign.x);
        const f32 y = floorf(a.y + (b.y - a.y + ts.y) * 0.5f) + 1.0f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(x, y), ImVec2(x + ts.x, y), u32_of(g_pal.primary, 0.8f), 1.0f);
    }
    return r;
}

// Centered on the glyph's own bounding box (icon glyphs differ in where they sit in their em box).
void ui_icon(ImDrawList* dl, ImVec2 c, const char* icon, f32 size, ImU32 col) {
    ImFont* f = g_fonts.regular ? g_fonts.regular : ImGui::GetFont();
    unsigned cp = 0;
    ImTextCharFromUtf8(&cp, icon, nullptr);
    const ImFontGlyph* g = f->GetFontBaked(size)->FindGlyph((ImWchar)cp);
    ImVec2 mid;
    if (g && g->X1 > g->X0) {
        mid = ImVec2((g->X0 + g->X1) * 0.5f, (g->Y0 + g->Y1) * 0.5f);
    } else {
        const ImVec2 ts = f->CalcTextSizeA(size, FLT_MAX, 0.0f, icon);
        mid = ImVec2(ts.x * 0.5f, ts.y * 0.5f);
    }
    dl->AddText(f, size, ImVec2(floorf(c.x - mid.x + 0.5f), floorf(c.y - mid.y + 0.5f)), col, icon);
}

bool ui_icon_button(const char* id, const char* icon, const char* tip, f32 size, bool on, bool enabled) {
    const f32 s = size > 0.0f ? size : ImGui::GetFrameHeight();
    ImGui::BeginDisabled(!enabled);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(s, s));
    const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImGui::EndDisabled();
    if (tip && enabled && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ui_tooltip("%s", tip);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const f32 round = ImGui::GetStyle().FrameRounding;
    if (on) dl->AddRectFilled(a, b, u32_of(g_pal.primary_container), round);
    // No hover box: the icon lights up (on_surface), and goes to the accent while pressed.
    ImVec4 col = on ? g_pal.on_primary_container : held ? g_pal.primary : hov ? g_pal.on_surface : g_pal.on_surface_variant;
    if (!enabled) col.w *= 0.4f;
    ui_icon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), icon, floorf(ImGui::GetFontSize() * 1.0f), u32_of(col));
    return pressed && enabled;
}

bool ui_nav_row(const char* id, const char* icon, const char* label, const char* hint, bool selected) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = floorf(ImGui::GetFrameHeight() + st.ItemSpacing.y * 0.5f);
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    const f32 round = st.FrameRounding;
    if (selected) dl->AddRectFilled(a, b, u32_of(g_pal.primary_container), round);
    else if (hov || held) ui_hot_rect(dl, a, b);
    const ImU32 ink = u32_of(selected ? g_pal.on_primary_container : g_pal.on_surface);
    f32 x = a.x + st.FramePadding.x;
    if (icon) {
        ui_icon(dl, ImVec2(x + fs * 0.55f, (a.y + b.y) * 0.5f), icon, fs, selected ? ink : u32_of(g_pal.on_surface_variant));
        x += fs * 1.1f + st.ItemInnerSpacing.x + 2.0f;
    }
    const f32 ty = floorf(a.y + (h - fs) * 0.5f);
    f32 right = b.x - st.FramePadding.x;
    if (hint && hint[0]) {
        const f32 sz = floorf(fs * 0.85f);
        const f32 hw = g_fonts.regular->CalcTextSizeA(sz, FLT_MAX, 0.0f, hint).x;
        dl->AddText(g_fonts.regular, sz, ImVec2(right - hw, floorf(a.y + (h - sz) * 0.5f)), u32_of(g_pal.on_surface_variant, 0.8f), hint);
        right -= hw + fs * 0.6f;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(ink));
    ImGui::RenderTextEllipsis(dl, ImVec2(x, ty), ImVec2(right, ty + fs * 1.3f), right, label, nullptr, nullptr);
    ImGui::PopStyleColor();
    return pressed;
}

bool ui_section_header(const char* label, const char* action_icon, const char* action_tip) {
    const f32 fs = ImGui::GetFontSize();
    const f32 sz = floorf(fs * 0.82f);
    const f32 h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(g_fonts.bold, sz, ImVec2(p.x + ImGui::GetStyle().FramePadding.x, floorf(p.y + (h - sz) * 0.5f)),
                u32_of(g_pal.on_surface_variant), label);
    bool clicked = false;
    if (action_icon) {
        const f32 s = floorf(h * 0.9f);
        ImGui::SetCursorScreenPos(ImVec2(p.x + w - s, p.y + (h - s) * 0.5f));
        clicked = ui_icon_button(label, action_icon, action_tip, s);
    }
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, h));
    return clicked;
}

bool ui_begin_chip_combo(const char* id, const char* label, f32 width, f32 slot_w, UiChipSlot* slot) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return false;
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 fs = ImGui::GetFontSize(), h = ImGui::GetFrameHeight();
    const f32 chev = floorf(fs * 0.7f);
    const f32 tw = ImGui::CalcTextSize(label).x;
    const f32 natural = floorf(tw + slot_w + st.FramePadding.x * 2.0f + chev + st.ItemInnerSpacing.x);
    const f32 bw = width > 0.0f && width < natural ? width : natural;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    const ImGuiID popup_id = ImGui::GetID("##chip_popup");
    const bool pressed = ImGui::InvisibleButton("##chip", ImVec2(bw, h));
    const bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    bool open = ImGui::IsPopupOpen(popup_id, ImGuiPopupFlags_None);
    if (pressed && !open) {
        ImGui::OpenPopupEx(popup_id, ImGuiPopupFlags_None);
        open = true;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(p.x + bw, p.y + h);
    if (open) dl->AddRectFilled(p, b, u32_of(g_pal.on_surface, 0.08f), st.FrameRounding);     // hover: the text lights up
    const ImU32 ink = u32_of(hov || open ? g_pal.on_surface : g_pal.on_surface_variant);
    const f32 cx = b.x - st.FramePadding.x - chev * 0.5f;
    const f32 slot_r = cx - chev * 0.5f - st.ItemInnerSpacing.x;
    const f32 text_l = p.x + st.FramePadding.x;
    const f32 text_r = slot_r - slot_w > text_l ? slot_r - slot_w : text_l;
    const f32 ty = floorf(p.y + st.FramePadding.y);
    if (text_r > text_l) {
        ImGui::PushStyleColor(ImGuiCol_Text, ink);
        ImGui::RenderTextEllipsis(dl, ImVec2(text_l, ty), ImVec2(text_r, ty + fs * 1.3f), text_r, label, nullptr, nullptr);
        ImGui::PopStyleColor();
    }
    if (slot) *slot = { dl, ImVec2(text_r, p.y), ImVec2(slot_r > text_r ? slot_r : text_r, b.y), ink };
    ui_icon(dl, ImVec2(cx, (p.y + b.y) * 0.5f), ICON_CHEVRON_DOWN, chev, ink);
    if (!open) {
        GImGui->NextWindowData.ClearFlags();     // like BeginCombo: a closed combo still consumes SetNextWindow*
        return false;                            // (else the next window, e.g. a tooltip, gets the popup's min width)
    }
    return ImGui::BeginComboPopup(popup_id, ImRect(p, b), ImGuiComboFlags_HeightLarge);
}

bool ui_combo_begin(const char* id, const char* preview, ImGuiComboFlags flags) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return ImGui::BeginCombo(id, preview, flags);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::CalcItemWidth(), h = ImGui::GetFrameHeight();
    ImDrawList* dl = win->DrawList;         // the frame's list (BeginCombo switches to the popup when open)
    const bool open = ImGui::BeginCombo(id, preview, flags);
    if (flags & (ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_WidthFitPreview)) return open;
    const ImVec2 a(pos.x + w - h, pos.y), b(pos.x + w, pos.y + h);
    const bool hov = !open && ImGui::IsMouseHoveringRect(pos, b) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const ImU32 bg = ImGui::GetColorU32(open ? ImGuiCol_FrameBgActive : hov ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
    dl->AddRectFilled(a, b, bg, ImGui::GetStyle().FrameRounding, ImDrawFlags_RoundRight);
    ui_icon(dl, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), open ? ICON_CHEVRON_UP : ICON_CHEVRON_DOWN, floorf(ImGui::GetFontSize() * 0.7f),
            ImGui::GetColorU32(hov || open ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    return open;
}

bool ui_checkbox(const char* label, bool* v, bool mixed) {
    const bool on = *v || mixed;
    // A smaller box than a field (2 px less padding), vertically centered on the row like the label.
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 pad_y = st.FramePadding.y > 3.0f ? st.FramePadding.y - 2.0f : st.FramePadding.y;
    const f32 s = ImGui::GetFontSize() + pad_y * 2.0f;
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + (st.FramePadding.y - pad_y)));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(st.FramePadding.x, pad_y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, floorf(s * 0.15f));
    if (on) {
        ImGui::PushStyleColor(ImGuiCol_CheckboxSelectedBg, g_pal.primary);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, theme_mix(g_pal.primary, g_pal.on_primary, 0.10f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, theme_mix(g_pal.primary, g_pal.on_primary, 0.18f));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, g_pal.on_primary);
    } else {        // no hover fill: the outline lights up
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, with_alpha(g_pal.on_surface, 0.06f));
        ImGui::PushStyleColor(ImGuiCol_CheckMark, g_pal.on_primary);
    }
    if (mixed) ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, true);
    const bool r = ImGui::Checkbox(label, v);
    if (mixed) ImGui::PopItemFlag();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    const bool hov = ImGui::IsItemHovered();
    if (!on) ImGui::GetWindowDrawList()->AddRect(ImVec2(p.x + 0.5f, p.y + 0.5f), ImVec2(p.x + s - 0.5f, p.y + s - 0.5f),
                                                 u32_of(hov ? g_pal.on_surface : g_pal.on_surface_variant), floorf(s * 0.15f), 1.5f);
    ui_jump_check(label, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().y);
    return r;
}
// ---- tooltips ----------------------------------------------------------------------------------------------
// Own padding (a tooltip takes WindowPadding from the style stack at its Begin, which may be a pushed 0) and
// wrapping at ~30 em.

static bool begin_tip(bool override_previous) {
    const f32 s = theme_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(floorf(10.0f * s), floorf(7.0f * s)));
    ImGui::BeginTooltipEx(override_previous ? ImGuiTooltipFlags_OverridePrevious : ImGuiTooltipFlags_None, ImGuiWindowFlags_None);
    ImGui::PopStyleVar();
    ImGui::PushTextWrapPos(floorf(ImGui::GetFontSize() * 30.0f));
    return true;
}

bool ui_begin_tooltip() { return begin_tip(false); }

bool ui_begin_item_tooltip() {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) return false;
    return begin_tip(false);
}

void ui_end_tooltip() {
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

static void ui_tooltip_v(const char* fmt, va_list args) {
    begin_tip(true);
    ImGui::TextV(fmt, args);
    ui_end_tooltip();
}

void ui_tooltip(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    ui_tooltip_v(fmt, args);
    va_end(args);
}

void ui_item_tooltip(const char* fmt, ...) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) return;
    va_list args;
    va_start(args, fmt);
    ui_tooltip_v(fmt, args);
    va_end(args);
}

bool ui_begin_pane(const char* id, ImVec2 size) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.container);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, floorf(ImGui::GetFontSize() * 0.35f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(floorf(ImGui::GetFontSize() * 0.45f), floorf(ImGui::GetFontSize() * 0.45f)));
    const bool r = ImGui::BeginChild(id, size, ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    return r;
}
bool ui_begin_dialog(const char* name, bool* p_open, ImGuiWindowFlags flags) {
    // The title bar height and font are taken at Begin: push them around it only.
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGui::PushFont(g_fonts.bold, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(st.FramePadding.x + 4.0f, floorf(st.FramePadding.y * 2.0f + 2.0f)));
    const bool r = ImGui::Begin(name, p_open, flags | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking);
    ImGui::PopStyleVar();
    ImGui::PopFont();
    return r;
}
