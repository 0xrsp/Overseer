// App shell (app/shell.h): custom title bar, sidebar, cards with splitters, panel placement, drop shadows.
#include "app/shell.h"
#include "app/accounts_ui.h"
#include "app/app.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "core/str.h"
#include "imgui_internal.h"
#include <windows.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
// Saved layout; sizes in unscaled pixels (× DPI scale when drawn).
struct Layout {
    f32 left_w, right_w, bottom_h;
    bool left, right, bottom;
    char right_tab[32], bottom_tab[32];
};
// Title bar areas from the last frame, for WM_NCHITTEST (client pixels).
struct TitleHot {
    ImRect items[8];        // interactive: menus, buttons
    u32 count;
    ImRect max_btn;
    f32 height;
    bool valid;
};
}  // namespace

static const Layout DEFAULT_LAYOUT = { 240.0f, 400.0f, 250.0f, true, true, false, "Browser", "Terminal" };
static Layout s_lay = DEFAULT_LAYOUT;
static TitleHot s_hot;
static PanelReg* s_focus_next;
static ImGuiWindow* s_shell_windows[16];    // host, menu bar, panels: kept behind everything else
static u32 s_shell_count;

static f32 S(f32 v) { return px(v * theme_scale()); }       // unscaled pixels → pixels (DPI × zoom)
static f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---- ini ---------------------------------------------------------------------------------------------------

static void* ini_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) { return strcmp(name, "Layout") ? nullptr : (void*)&s_lay; }

static void ini_line(ImGuiContext*, ImGuiSettingsHandler*, void*, const char* line) {
    f32 f;
    int i;
    char s[32];
    if (sscanf(line, "Left=%f", &f) == 1) s_lay.left_w = f;
    else if (sscanf(line, "Right=%f", &f) == 1) s_lay.right_w = f;
    else if (sscanf(line, "Bottom=%f", &f) == 1) s_lay.bottom_h = f;
    else if (sscanf(line, "ShowLeft=%d", &i) == 1) s_lay.left = i != 0;
    else if (sscanf(line, "ShowRight=%d", &i) == 1) s_lay.right = i != 0;
    else if (sscanf(line, "ShowBottom=%d", &i) == 1) s_lay.bottom = i != 0;
    else if (sscanf(line, "RightTab=%31[^\r\n]", s) == 1) str_copy(s_lay.right_tab, sizeof(s_lay.right_tab), s);
    else if (sscanf(line, "BottomTab=%31[^\r\n]", s) == 1) str_copy(s_lay.bottom_tab, sizeof(s_lay.bottom_tab), s);
}

static void ini_write(ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* buf) {
    buf->appendf("[%s][Layout]\nLeft=%.0f\nRight=%.0f\nBottom=%.0f\nShowLeft=%d\nShowRight=%d\nShowBottom=%d\nRightTab=%s\nBottomTab=%s\n\n",
                 h->TypeName, s_lay.left_w, s_lay.right_w, s_lay.bottom_h, s_lay.left, s_lay.right, s_lay.bottom, s_lay.right_tab,
                 s_lay.bottom_tab);
}

void shell_init() {
    ImGuiSettingsHandler h;
    h.TypeName = "AdeShell";
    h.TypeHash = ImHashStr("AdeShell");
    h.ReadOpenFn = ini_open;
    h.ReadLineFn = ini_line;
    h.WriteAllFn = ini_write;
    ImGui::AddSettingsHandler(&h);
}

static void layout_changed() { ImGui::MarkIniSettingsDirty(); }

void shell_reset_layout() {
    s_lay = DEFAULT_LAYOUT;
    layout_changed();
}

// ---- panels ------------------------------------------------------------------------------------------------

static bool* area_shown(u8 dock) {
    return dock == DOCK_LEFT ? &s_lay.left : dock == DOCK_RIGHT ? &s_lay.right : dock == DOCK_BOTTOM ? &s_lay.bottom : nullptr;
}

static char* area_tab(u8 dock) { return dock == DOCK_RIGHT ? s_lay.right_tab : dock == DOCK_BOTTOM ? s_lay.bottom_tab : nullptr; }

void shell_reveal(PanelReg* p) {
    if (!p) return;
    p->open = true;
    if (bool* shown = area_shown(p->dock)) {
        if (!*shown) layout_changed();
        *shown = true;
    }
    if (char* tab = area_tab(p->dock)) str_copy(tab, 32, p->title);
    s_focus_next = p;
}

// Open panels of one area; the selected one (by saved title, else the first) in *active.
static u32 area_panels(u8 dock, PanelReg** out, u32 cap, PanelReg** active) {
    u32 n = 0;
    *active = nullptr;
    const char* want = area_tab(dock);
    for (PanelReg* p = panel_first(); p && n < cap; p = p->next) {
        if (p->dock != dock || !p->open) continue;
        out[n++] = p;
        if (want && !strcmp(p->title, want)) *active = p;
    }
    if (!*active && n) *active = out[0];
    return n;
}

static const char* panel_icon(const char* title) {
    if (!strcmp(title, "Browser")) return ICON_GLOBE;
    if (!strcmp(title, "Changes")) return ICON_EDIT;
    if (!strcmp(title, "Terminal")) return ICON_TERMINAL;
    if (!strcmp(title, "Projects")) return ICON_FOLDER;
    if (!strcmp(title, "Chat")) return ICON_CHAT;
    return ICON_DOCUMENT;
}

static void keep_behind(ImGuiWindow* w) {
    if (w && s_shell_count < ARRAY_COUNT(s_shell_windows)) s_shell_windows[s_shell_count++] = w;
}

// A panel as an undecorated window filling `r` (screen pixels).
// extra: more window flags (the chat scrolls its own list: no outer scrollbar).
static void panel_window(PanelReg* p, ImRect r, ImVec2 pad, ImGuiWindowFlags extra = 0) {
    ImGui::SetNextWindowPos(r.Min);
    ImGui::SetNextWindowSize(ImVec2(r.GetWidth() > 1 ? r.GetWidth() : 1, r.GetHeight() > 1 ? r.GetHeight() : 1));
    if (s_focus_next == p) {
        ImGui::SetNextWindowFocus();
        s_focus_next = nullptr;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                   ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoDocking | extra;
    const bool visible = ImGui::Begin(p->title, nullptr, flags);
    ImGui::PopStyleVar(3);
    keep_behind(ImGui::GetCurrentWindow());
    if (visible) p->draw();
    ImGui::End();
}

// ---- drawing helpers ---------------------------------------------------------------------------------------

static void card(ImDrawList* dl, ImRect r) {
    const f32 round = S(12.0f);
    dl->AddRectFilled(r.Min, r.Max, col32(g_pal.surface), round);
    dl->AddRect(r.Min, r.Max, col32(g_pal.outline_variant), round, 1.0f);
}

// Draggable gap between areas. `value` (unscaled) grows by `sign` × the mouse movement, clamped to lo..hi.
static void splitter(const char* id, ImRect r, bool vertical, f32* value, f32 sign, f32 lo, f32 hi) {
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::InvisibleButton(id, ImVec2(r.GetWidth() > 1 ? r.GetWidth() : 1, r.GetHeight() > 1 ? r.GetHeight() : 1));
    const bool hov = ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNone), act = ImGui::IsItemActive();
    if (hov || act) ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
    if (act) {
        const ImGuiIO& io = ImGui::GetIO();
        const f32 d = (vertical ? io.MouseDelta.x : io.MouseDelta.y) / theme_scale();
        const f32 v = clampf(*value + sign * d, lo, hi > lo ? hi : lo);
        if (v != *value) {
            *value = v;
            layout_changed();
        }
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
        *value = vertical ? (sign > 0 ? DEFAULT_LAYOUT.left_w : DEFAULT_LAYOUT.right_w) : DEFAULT_LAYOUT.bottom_h;
        layout_changed();
    }
    if (act || hov) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 c = r.GetCenter();
        const f32 t = S(1.5f), len = vertical ? r.GetHeight() : r.GetWidth();
        const f32 half = len * 0.5f - S(14.0f);
        const ImU32 col = col32(act ? g_pal.primary : g_pal.outline, act ? 0.9f : 0.6f);
        if (vertical) dl->AddRectFilled(ImVec2(c.x - t, c.y - half), ImVec2(c.x + t, c.y + half), col, t);
        else dl->AddRectFilled(ImVec2(c.x - half, c.y - t), ImVec2(c.x + half, c.y + t), col, t);
    }
}

// Tab header of a card (Material primary tabs: icon + label, accent indicator under the selected one) with a
// hide button on the right. Returns the tab clicked (or null); *hide when the hide button was clicked.
static PanelReg* card_tabs(ImRect r, PanelReg** list, u32 n, PanelReg* active, bool* hide, const char* hide_tip) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 pad = S(10.0f);
    PanelReg* clicked = nullptr;
    f32 x = r.Min.x + pad * 0.6f;
    for (u32 i = 0; i < n; ++i) {
        PanelReg* p = list[i];
        const f32 tw = text_width(g_fonts.bold, fs, p->title, nullptr);
        const f32 w = px(tw + fs * 1.3f + pad * 1.6f);
        const ImVec2 a(x, r.Min.y + S(5.0f)), b(x + w, r.Max.y - S(5.0f));
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(p->title);
        if (ImGui::InvisibleButton("##tab", ImVec2(b.x - a.x, b.y - a.y))) clicked = p;
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        const bool sel = p == active;
        if (hov && !sel) dl->AddRectFilled(a, b, col32(g_pal.on_surface, 0.06f), S(7.0f));
        const ImU32 ink = col32(sel ? g_pal.on_surface : g_pal.on_surface_variant);
        const f32 cy = (a.y + b.y) * 0.5f;
        ui_icon(dl, ImVec2(a.x + pad * 0.8f + fs * 0.5f, cy), panel_icon(p->title), fs, sel ? col32(g_pal.primary) : ink);
        dl->AddText(sel ? g_fonts.bold : g_fonts.regular, fs, ImVec2(a.x + pad * 0.8f + fs * 1.3f, px(cy - fs * 0.5f) - 1), ink, p->title);
        if (sel) {
            const f32 ih = S(3.0f);
            dl->AddRectFilled(ImVec2(a.x + pad * 0.6f, r.Max.y - ih), ImVec2(b.x - pad * 0.6f, r.Max.y), col32(g_pal.primary), ih,
                              ImDrawFlags_RoundTop);
        }
        x = b.x + S(2.0f);
    }
    dl->AddLine(ImVec2(r.Min.x + 1, r.Max.y), ImVec2(r.Max.x - 1, r.Max.y), col32(g_pal.outline_variant));
    const f32 bs = ImGui::GetFrameHeight();
    ImGui::SetCursorScreenPos(ImVec2(r.Max.x - pad * 0.5f - bs, r.Min.y + (r.GetHeight() - bs) * 0.5f));
    *hide = ui_icon_button("##hide", ICON_CLOSE, hide_tip, bs);
    return clicked;
}

// ---- title bar ---------------------------------------------------------------------------------------------

static void hot_add(ImRect r) {
    if (s_hot.count < ARRAY_COUNT(s_hot.items)) s_hot.items[s_hot.count++] = r;
}

// The Overseer logo, "hub" (same shapes, colors and numbers as tools/gen_logo.py, including its heavier variant
// below 48 px): graphite tile, a center disc, three satellites on an orbit broken around them. Gradients run from
// the top left to the bottom right, each over the span given in unit coordinates of the tile.
static void app_mark(ImDrawList* dl, ImVec2 c, f32 size) {
    const ImVec2 a(px(c.x - size * 0.5f), px(c.y - size * 0.5f)), b(a.x + size, a.y + size);
    const ImVec2 m(a.x + size * 0.5f, a.y + size * 0.5f);
    const f32 t = ImClamp((size - 16.0f) / 32.0f, 0.0f, 1.0f);      // 0 at 16 px .. 1 from 48 px up
    auto mix = [t](f32 small, f32 large) { return small + (large - small) * t; };
    auto gray = [](f32 v) { const u32 g = (u32)(v + 0.5f); return IM_COL32(g, g, g, 0xFF); };
    auto shade = [&](int v0, f32 from, f32 to, ImU32 c0, ImU32 c1) {
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, ImVec2(a.x + from * size, a.y + from * size),
                                                      ImVec2(a.x + to * size, a.y + to * size), c0, c1);
    };
    int v0 = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32_WHITE, size * 0.225f);
    shade(v0, 0.0f, 1.0f, gray(0x46), gray(0x10));

    const f32 orbit_r = 0.29f, w = mix(0.085f, 0.042f), gap = mix(0.05f, 0.035f), core = mix(0.14f, 0.115f);
    const f32 ang[3] = { -45.0f, 75.0f, 190.0f };
    const f32 rad[3] = { mix(0.105f, 0.072f), mix(0.09f, 0.058f), mix(0.095f, 0.062f) };
    f32 half[3];                                                      // orbit gap half-angles around the satellites
    for (int i = 0; i < 3; ++i) half[i] = 2.0f * asinf((rad[i] + gap) / (2.0f * orbit_r));
    v0 = dl->VtxBuffer.Size;
    for (int i = 0; i < 3; ++i) {
        const f32 from = ang[i] * IM_PI / 180.0f + half[i];
        const f32 to = (i < 2 ? ang[i + 1] : ang[0] + 360.0f) * IM_PI / 180.0f - half[(i + 1) % 3];
        dl->PathArcTo(m, orbit_r * size, from, to, 0);
        dl->PathStroke(IM_COL32_WHITE, w * size);
    }
    shade(v0, 0.2f, 0.8f, gray(mix(0xE8, 0xD4)), gray(mix(0xA0, 0x73)));
    v0 = dl->VtxBuffer.Size;
    for (int i = 0; i < 3; ++i) {
        const f32 r = ang[i] * IM_PI / 180.0f;
        dl->AddCircleFilled(ImVec2(m.x + cosf(r) * orbit_r * size, m.y + sinf(r) * orbit_r * size), rad[i] * size, IM_COL32_WHITE);
    }
    shade(v0, 0.2f, 0.8f, gray(0xF5), gray(0xD4));
    v0 = dl->VtxBuffer.Size;
    dl->AddCircleFilled(m, core * size, IM_COL32_WHITE);
    shade(v0, 0.4f, 0.6f, gray(0xFA), gray(0xE5));
}

// Project / session title of the active session.
static void breadcrumb(char* project, u32 pcap, char* title, u32 tcap) {
    project[0] = title[0] = 0;
    const i32 a = g_sessions.active;
    if (a < 0 || (u32)a >= g_sessions.count) return;
    const OpenSession* o = &g_sessions.open[a];
    if (const Project* p = projects_find(&g_projects, o->project)) str_copy(project, pcap, p->name[0] ? p->name : p->id);
    sess_lock_read(o->s);
    if (const SessionHeader* h = sess_header(o->s)) str_copy(title, tcap, h->title[0] ? h->title : "Untitled session");
    sess_unlock_read(o->s);
}

// ---- interface zoom ----------------------------------------------------------------------------------------

static f64 s_zoom_note_until;       // ImGui time until which the title bar shows the zoom level

// dir +1 / -1: next step up / down from the current zoom; 0: back to the default.
static void zoom_step(int dir) {
    u32 n = 0;
    const f32* steps = theme_zoom_steps(&n);
    const f32 cur = g_config.ui_zoom;
    f32 z = CONFIG_UI_ZOOM_DEFAULT;
    if (dir > 0) {
        z = steps[n - 1];
        for (u32 i = 0; i < n; ++i)
            if (steps[i] > cur + 0.001f) { z = steps[i]; break; }
    } else if (dir < 0) {
        z = steps[0];
        for (u32 i = 0; i < n; ++i)
            if (steps[i] < cur - 0.001f) z = steps[i];
    }
    g_config.ui_zoom = z;
    theme_set_zoom(z);
    state_config_changed();
    s_zoom_note_until = ImGui::GetTime() + 1.5;
    app_wake_in(1.6);
}

// The terminal is a tab of the side panel: Ctrl+J shows it, or hides the side panel when it is already showing.
static bool terminal_shown() { return s_lay.right && !strcmp(s_lay.right_tab, "Terminal"); }

static void toggle_terminal() {
    if (terminal_shown()) {
        s_lay.right = false;
        layout_changed();
    } else {
        shell_reveal(panel_find("Terminal"));
    }
}

static void set_theme(const char* id) {
    str_copy(g_config.theme, sizeof(g_config.theme), id);
    theme_set(g_config.theme);
    state_config_changed();
}

static void view_menu() {
    if (!ImGui::BeginMenu("View")) return;
    if (ImGui::MenuItem("Sidebar", "Ctrl+B", s_lay.left)) { s_lay.left = !s_lay.left; layout_changed(); }
    if (ImGui::MenuItem("Side panel", "Ctrl+Alt+B", s_lay.right)) { s_lay.right = !s_lay.right; layout_changed(); }
    if (ImGui::MenuItem("Terminal", "Ctrl+J", terminal_shown())) toggle_terminal();
    ImGui::Separator();
    for (PanelReg* p = panel_first(); p; p = p->next)
        if (p->dock == DOCK_RIGHT && ImGui::MenuItem(p->title)) shell_reveal(p);
    ImGui::Separator();
    if (ImGui::BeginMenu("Theme")) {
        for (u32 i = 0; i < theme_count(); ++i)
            if (ImGui::MenuItem(theme_name(i), nullptr, str_ieq(theme_id(i), g_config.theme))) set_theme(theme_id(i));
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Zoom in", "Ctrl+=")) zoom_step(1);
    if (ImGui::MenuItem("Zoom out", "Ctrl+-")) zoom_step(-1);
    char reset[48];
    snprintf(reset, sizeof(reset), "Reset zoom (%d %%)", (int)(g_config.ui_zoom * 100.0f + 0.5f));
    if (ImGui::MenuItem(reset, "Ctrl+0")) zoom_step(0);
    ImGui::Separator();
    if (ImGui::MenuItem("Reset layout")) shell_reset_layout();
    ImGui::EndMenu();
}

// Menus in their own window (a menu bar), so HOOK_MENU hooks keep using ImGui::BeginMenu("File") and merge.
static f32 menus(ImVec2 pos, f32 title_h) {
    const f32 fs = ImGui::GetFontSize();
    const ImVec2 fp(S(8.0f), fmaxf(1.0f, px((title_h - fs) * 0.5f - S(4.0f))));
    const f32 bar_h = fs + fp.y * 2.0f;
    ImGui::SetNextWindowPos(ImVec2(pos.x, px(pos.y + (title_h - bar_h) * 0.5f)));
    ImGui::SetNextWindowSize(ImVec2(fs * 24.0f, bar_h));     // room for hook menus; drag area starts after the last one
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, fp);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(4.0f), S(6.0f)));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                   ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking;
    f32 end_x = pos.x;
    ImGui::Begin("##ade_menus", nullptr, flags);
    ImGui::PopStyleVar(2);
    keep_behind(ImGui::GetCurrentWindow());
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
    if (ImGui::BeginMenuBar()) {
        ImGui::PopStyleVar(2);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(9.0f), S(4.0f)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(8.0f), S(6.0f)));
        ImGui::PopStyleColor();
        // "File" first; hooks append to it (same label = same menu), Exit comes last.
        if (ImGui::BeginMenu("File")) ImGui::EndMenu();
        hooks_run(HOOK_MENU);
        if (ImGui::BeginMenu("File")) {
            ImGui::Separator();
            if (ImGui::MenuItem("Exit")) app_quit();
            ImGui::EndMenu();
        }
        view_menu();
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
        end_x = ImGui::GetCursorScreenPos().x;
        ImGui::EndMenuBar();
        ImGui::PopStyleVar(2);
    } else {
        ImGui::PopStyleVar(2);
    }
    ImGui::PopStyleColor();
    ImGui::End();
    hot_add(ImRect(pos.x, pos.y, end_x, pos.y + title_h));
    return end_x;
}

// Windows caption button (46 × title height, Segoe glyph at 10 px like the system's).
static bool caption_button(const char* id, const char* icon, ImRect r, bool close) {
    ImGui::SetCursorScreenPos(r.Min);
    const bool pressed = ImGui::InvisibleButton(id, r.GetSize());
    const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 ink = col32(g_pal.on_surface, app_window_active() ? 0.9f : 0.5f);
    if (close && (hov || held)) {
        dl->AddRectFilled(r.Min, r.Max, held ? IM_COL32(0xC4, 0x2B, 0x1C, 0xE6) : IM_COL32(0xC4, 0x2B, 0x1C, 0xFF));
        ink = IM_COL32_WHITE;
    } else if (hov || held) {
        dl->AddRectFilled(r.Min, r.Max, col32(g_pal.on_surface, held ? 0.12f : 0.07f));
    }
    ui_icon(dl, r.GetCenter(), icon, S(11.0f), ink);
    return pressed;
}

static void title_bar(f32 w, f32 th) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 pad = S(10.0f);
    s_hot.count = 0;
    s_hot.height = th;
    HWND hwnd = (HWND)app_hwnd();

    app_mark(dl, ImVec2(pad + S(8.0f), th * 0.5f), px(th * 0.56f));
    const f32 menus_end = menus(ImVec2(pad + S(20.0f), 0.0f), th);

    // Right: caption buttons, then the toggles.
    const f32 cw = S(46.0f);
    const bool zoomed = IsZoomed(hwnd) != 0;
    ImRect rc(w - cw, 0, w, th), rm(w - 2 * cw, 0, w - cw, th), rn(w - 3 * cw, 0, w - 2 * cw, th);
    if (caption_button("##close", ICON_WIN_CLOSE, rc, true)) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    caption_button("##max", zoomed ? ICON_WIN_RESTORE : ICON_WIN_MAXIMIZE, rm, false);     // clicks arrive as HTMAXBUTTON
    if (caption_button("##min", ICON_WIN_MINIMIZE, rn, false)) ShowWindow(hwnd, SW_MINIMIZE);
    hot_add(rc);
    hot_add(rn);
    s_hot.max_btn = rm;

    const f32 bs = px(th * 0.8f), gap = S(1.0f);
    f32 x = rn.Min.x - S(10.0f) - bs;
    const f32 by = px((th - bs) * 0.5f);
    const bool dark = theme_is_dark();
    struct Toggle { const char* id; const char* icon; const char* tip; bool* on; };
    const Toggle toggles[] = {
        { "##t_right", ICON_DOCK_RIGHT, "Side panel: browser, changes, terminal (Ctrl+Alt+B)", &s_lay.right },
        { "##t_left", ICON_DOCK_LEFT, "Sidebar (Ctrl+B)", &s_lay.left },
    };
    ImGui::SetCursorScreenPos(ImVec2(x, by));
    if (ui_icon_button("##theme", dark ? ICON_SUN : ICON_MOON, dark ? "Switch to the light theme" : "Switch to the dark theme", bs))
        set_theme(dark ? "light" : "dark");
    const f32 right_end = x + bs;
    x -= S(6.0f);
    for (const Toggle& t : toggles) {
        x -= bs + gap;
        ImGui::SetCursorScreenPos(ImVec2(x, by));
        if (ui_icon_button(t.id, t.icon, t.tip, bs, *t.on)) {
            *t.on = !*t.on;
            layout_changed();
        }
    }
    hot_add(ImRect(x, 0, right_end, th));
    if (ImGui::GetTime() < s_zoom_note_until) {     // the zoom level, briefly, after it changed
        char z[16];
        snprintf(z, sizeof(z), "%d %%", (int)(g_config.ui_zoom * 100.0f + 0.5f));
        const f32 zw = text_width(g_fonts.bold, fs, z, nullptr) + S(16.0f), zh = px(fs * 1.6f);
        const ImVec2 za(x - S(10.0f) - zw, px((th - zh) * 0.5f));
        dl->AddRectFilled(za, ImVec2(za.x + zw, za.y + zh), col32(g_pal.primary_container), zh * 0.5f);
        dl->AddText(g_fonts.bold, fs, ImVec2(za.x + S(8.0f), px(za.y + (zh - fs) * 0.5f) - 1), col32(g_pal.on_primary_container), z);
        x = za.x;
    }

    // Center: project / session.
    char project[128], title[256];
    breadcrumb(project, sizeof(project), title, sizeof(title));
    if (title[0]) {
        const f32 sz = fs;
        const char* sep = "  /  ";
        const f32 pw = text_width(g_fonts.regular, sz, project, nullptr), sw = text_width(g_fonts.regular, sz, sep, nullptr);
        const f32 tw = text_width(g_fonts.bold, sz, title, nullptr);
        const f32 lo = menus_end + S(24.0f), hi = x - S(24.0f);
        const f32 total = pw + sw + tw;
        f32 bx = px((w - total) * 0.5f);
        if (bx + total > hi) bx = hi - total;
        if (bx < lo) bx = lo;
        const f32 ty = px((th - sz) * 0.5f) - 1;
        dl->PushClipRect(ImVec2(lo, 0), ImVec2(hi > lo ? hi : lo, th), true);
        dl->AddText(g_fonts.regular, sz, ImVec2(bx, ty), col32(g_pal.on_surface_variant), project);
        dl->AddText(g_fonts.regular, sz, ImVec2(bx + pw, ty), col32(g_pal.outline), sep);
        ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface);
        ImGui::PushFont(g_fonts.bold, 0.0f);
        const f32 tx = bx + pw + sw;
        ImGui::RenderTextEllipsis(dl, ImVec2(tx, ty), ImVec2(hi, ty + sz * 1.3f), hi, title, nullptr, nullptr);
        ImGui::PopFont();
        ImGui::PopStyleColor();
        dl->PopClipRect();
    }
    s_hot.valid = true;
}

// ---- sidebar footer ----------------------------------------------------------------------------------------

static void sidebar_footer(ImRect r) {
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, S(2.0f)));
    ImGui::BeginGroup();
    ImGui::PushItemWidth(r.GetWidth());
    // Content region of the host is the whole window: limit the rows to the sidebar width with a child-less clip.
    ImGui::PushClipRect(r.Min, r.Max, true);
    const f32 w = r.GetWidth();
    ImGui::SetCursorScreenPos(r.Min);
    ImGui::Dummy(ImVec2(w, 0));
    ImGui::SetCursorScreenPos(r.Min);
    // ui_nav_row sizes itself to the content region: narrow it with an invisible table-free trick (indent the max x).
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    const f32 old_max = win->WorkRect.Max.x;
    win->WorkRect.Max.x = r.Max.x;
    win->ContentRegionRect.Max.x = r.Max.x;
    if (ui_nav_row("##nav_accounts", ICON_PERSON, "Accounts")) accounts_ui_open();
    if (ui_nav_row("##nav_settings", ICON_SETTINGS, "Settings", "Ctrl+,")) settings_ui_open();
    win->WorkRect.Max.x = old_max;
    win->ContentRegionRect.Max.x = old_max;
    ImGui::PopClipRect();
    ImGui::PopItemWidth();
    ImGui::EndGroup();
    ImGui::PopStyleVar();
}

// ---- frame -------------------------------------------------------------------------------------------------

static void hotkeys() {
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.KeyCtrl) return;
    // Zoom: Ctrl+= (also Ctrl+Shift+= = Ctrl++), Ctrl+-, Ctrl+0 and the keypad keys.
    if (!io.KeyAlt) {
        if (ImGui::IsKeyPressed(ImGuiKey_Equal) || ImGui::IsKeyPressed(ImGuiKey_KeypadAdd)) zoom_step(1);
        else if (ImGui::IsKeyPressed(ImGuiKey_Minus) || ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract)) zoom_step(-1);
        else if (ImGui::IsKeyPressed(ImGuiKey_0, false) || ImGui::IsKeyPressed(ImGuiKey_Keypad0, false)) zoom_step(0);
    }
    if (io.KeyShift) return;
    if (ImGui::IsKeyPressed(ImGuiKey_B, false)) {
        if (io.KeyAlt) s_lay.right = !s_lay.right;
        else s_lay.left = !s_lay.left;
        layout_changed();
    } else if (!io.KeyAlt && (ImGui::IsKeyPressed(ImGuiKey_J, false) || ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false))) {
        toggle_terminal();
    }
}

void shell_draw() {
    s_shell_count = 0;
    hotkeys();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const f32 W = vp->Size.x, H = vp->Size.y;
    const f32 fs = ImGui::GetFontSize();
    const f32 th = px(fs * 2.1f);         // compact title bar
    const f32 m = S(8.0f);
    const f32 scale = theme_scale();

    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, g_pal.page);
    const ImGuiWindowFlags host_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoDocking |
                                        ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::Begin("##ade_shell", nullptr, host_flags);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    keep_behind(ImGui::GetCurrentWindow());     // first: ends up at the very back
    ImDrawList* dl = ImGui::GetWindowDrawList();

    title_bar(W, th);

    // Areas (screen pixels). Sizes are clamped so the center keeps a usable width.
    const f32 min_center = 480.0f;         // the chat keeps room for the composer's selectors
    const f32 avail_w = W / scale;
    PanelReg* left[4];
    PanelReg* right[8];
    PanelReg* bottom[4];
    PanelReg* center[4];
    PanelReg *left_a, *right_a, *bottom_a, *center_a;
    const u32 nl = area_panels(DOCK_LEFT, left, 4, &left_a), nr = area_panels(DOCK_RIGHT, right, 8, &right_a);
    const u32 nb = area_panels(DOCK_BOTTOM, bottom, 4, &bottom_a), nc = area_panels(DOCK_CENTER, center, 4, &center_a);
    const bool show_l = s_lay.left && nl, show_r = s_lay.right && nr, show_b = s_lay.bottom && nb;
    s_lay.left_w = clampf(s_lay.left_w, 190.0f, 480.0f);
    s_lay.right_w = clampf(s_lay.right_w, 300.0f, fmaxf(300.0f, avail_w - (show_l ? s_lay.left_w : 0.0f) - min_center));
    s_lay.bottom_h = clampf(s_lay.bottom_h, 110.0f, fmaxf(110.0f, (H - th) / scale * 0.75f));
    const f32 L = show_l ? S(s_lay.left_w) : m, R = show_r ? S(s_lay.right_w) : 0.0f, B = show_b ? S(s_lay.bottom_h) : 0.0f;
    const f32 top = th, bot = H - m;
    const f32 cx0 = L, cx1 = show_r ? W - m - R - m : W - m;
    const ImRect center_r(cx0, top, cx1, show_b ? bot - B - m : bot);
    const ImRect bottom_r(cx0, bot - B, cx1, bot);
    const ImRect right_r(W - m - R, top, W - m, bot);

    // Sidebar: its panel on the page color, Accounts / Settings at the bottom.
    if (show_l) {
        const f32 row_h = floorf(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 0.5f);
        const f32 foot_h = row_h * 2 + S(2.0f) + S(10.0f);
        const ImRect foot(m, bot - foot_h + S(6.0f), L - m, bot);
        dl->AddLine(ImVec2(m + S(4.0f), foot.Min.y - S(4.0f)), ImVec2(L - m - S(4.0f), foot.Min.y - S(4.0f)), col32(g_pal.outline_variant));
        sidebar_footer(foot);
        splitter("##split_left", ImRect(L - m, top, L, bot), true, &s_lay.left_w, 1.0f, 190.0f, 480.0f);
    }
    if (nc) card(dl, center_r);
    if (show_b) {
        card(dl, bottom_r);
        splitter("##split_bottom", ImRect(cx0 + S(16.0f), center_r.Max.y, cx1 - S(16.0f), bottom_r.Min.y), false, &s_lay.bottom_h, -1.0f,
                 110.0f, (H - th) / scale * 0.75f);
    }
    ImRect right_body = right_r;
    if (show_r) {
        card(dl, right_r);
        splitter("##split_right", ImRect(cx1, top + S(16.0f), right_r.Min.x, bot - S(16.0f)), true, &s_lay.right_w, -1.0f, 300.0f,
                 avail_w - (show_l ? s_lay.left_w : 0.0f) - min_center);
        const f32 hh = px(fs * 2.6f);
        bool hide = false;
        if (PanelReg* t = card_tabs(ImRect(right_r.Min.x, right_r.Min.y, right_r.Max.x, right_r.Min.y + hh), right, nr, right_a, &hide,
                                    "Hide the side panel (Ctrl+Alt+B)")) {
            right_a = t;
            str_copy(s_lay.right_tab, sizeof(s_lay.right_tab), t->title);
            layout_changed();
        }
        if (hide) {
            s_lay.right = false;
            layout_changed();
        }
        right_body = ImRect(right_r.Min.x + 1, right_r.Min.y + hh + 1, right_r.Max.x - 1, right_r.Max.y - S(4.0f));
    }
    ImGui::End();

    // Panels.
    if (show_l) panel_window(left_a, ImRect(0, top, L - m, bot - (ImGui::GetFrameHeight() * 2 + S(22.0f))), ImVec2(m, S(2.0f)));
    if (nc) panel_window(center_a, ImRect(center_r.Min.x + 1, center_r.Min.y + 1, center_r.Max.x - 1, center_r.Max.y - S(2.0f)),
                         ImVec2(S(10.0f), 0.0f), ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    if (show_b) panel_window(bottom_a, ImRect(bottom_r.Min.x + 1, bottom_r.Min.y + S(3.0f), bottom_r.Max.x - 1, bottom_r.Max.y - S(6.0f)),
                             ImVec2(S(10.0f), S(4.0f)));
    if (show_r && right_a) panel_window(right_a, right_body, ImVec2(S(10.0f), S(8.0f)));
    (void)nb;

    // Floating panels keep a normal window.
    for (PanelReg* p = panel_first(); p; p = p->next) {
        if (p->dock != DOCK_FLOATING || !p->open) continue;
        ImGui::SetNextWindowSize(ImVec2(fs * 40, fs * 30), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(p->title, &p->open, ImGuiWindowFlags_NoCollapse)) p->draw();
        ImGui::End();
    }

    // Shell windows stay behind dialogs / popups, in registration order: host at the very back, menus, panels.
    for (u32 i = s_shell_count; i-- > 0;) ImGui::BringWindowToDisplayBack(s_shell_windows[i]);
}

// ---- hit testing -------------------------------------------------------------------------------------------

f32 shell_title_height() { return s_hot.valid ? s_hot.height : 0.0f; }

static bool is_shell_window(const ImGuiWindow* w) {
    for (u32 i = 0; i < s_shell_count; ++i)
        if (s_shell_windows[i] == w) return true;
    return false;
}

// A dialog, popup or menu (anything but the shell's own windows) covers the point.
static bool over_floating(ImVec2 pt) {
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (!g) return false;
    for (ImGuiWindow* w : g->Windows) {
        if (!w->Active || w->Hidden || (w->Flags & ImGuiWindowFlags_ChildWindow) || is_shell_window(w)) continue;
        if (w->Rect().Contains(pt)) return true;
    }
    return false;
}

i32 shell_hit_test(i32 x, i32 y) {
    if (!s_hot.valid) return HTCLIENT;
    HWND hwnd = (HWND)app_hwnd();
    const UINT dpi = GetDpiForWindow(hwnd);
    const i32 border = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
    RECT rc;
    GetClientRect(hwnd, &rc);
    if (!IsZoomed(hwnd) && y < border) {
        if (x < border * 2) return HTTOPLEFT;
        if (x >= rc.right - border * 2) return HTTOPRIGHT;
        return HTTOP;
    }
    if ((f32)y >= s_hot.height) return HTCLIENT;
    const ImVec2 pt((f32)x, (f32)y);
    if (over_floating(pt)) return HTCLIENT;
    if (s_hot.max_btn.Contains(pt)) return HTMAXBUTTON;
    for (u32 i = 0; i < s_hot.count; ++i)
        if (s_hot.items[i].Contains(pt)) return HTCLIENT;
    return HTCAPTION;
}
