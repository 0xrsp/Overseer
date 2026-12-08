// App shell (app/shell.h): custom title bar, sidebar, cards with splitters, panel placement, drop shadows.
#include "app/shell.h"
#include "app/accounts_ui.h"
#include "app/app.h"
#include "app/browser_panel.h"
#include "app/chat_find.h"
#include "app/chat_search_ui.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/palette.h"
#include "app/panel.h"
#include "app/quit.h"
#include "app/scratchpad.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/tasks_header.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <windows.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
// Saved layout; sizes in unscaled pixels (× DPI scale when drawn). The sidebar is always shown; the side panel can
// be hidden (SidePanel=0; older layout.ini files may still carry ShowLeft / ShowRight from before: ignored).
struct Layout {
    f32 left_w, right_w, bottom_h;
    bool right, bottom;
    char right_tab[32], bottom_tab[32];
};
// Title bar areas from the last frame, for WM_NCHITTEST (client pixels).
struct TitleHot {
    ImRect items[12];        // interactive: menus, buttons
    u32 count;
    ImRect max_btn;
    f32 height;
    bool valid;
};
}  // namespace

static const Layout DEFAULT_LAYOUT = { 240.0f, 400.0f, 250.0f, true, false, "Browser", "Terminal" };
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
    else if (sscanf(line, "SidePanel=%d", &i) == 1) s_lay.right = i != 0;
    else if (sscanf(line, "ShowBottom=%d", &i) == 1) s_lay.bottom = i != 0;
    else if (sscanf(line, "RightTab=%31[^\r\n]", s) == 1) str_copy(s_lay.right_tab, sizeof(s_lay.right_tab), s);
    else if (sscanf(line, "BottomTab=%31[^\r\n]", s) == 1) str_copy(s_lay.bottom_tab, sizeof(s_lay.bottom_tab), s);
}

static void ini_write(ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* buf) {
    buf->appendf("[%s][Layout]\nLeft=%.0f\nRight=%.0f\nBottom=%.0f\nSidePanel=%d\nShowBottom=%d\nRightTab=%s\nBottomTab=%s\n\n",
                 h->TypeName, s_lay.left_w, s_lay.right_w, s_lay.bottom_h, s_lay.right, s_lay.bottom, s_lay.right_tab, s_lay.bottom_tab);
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

// The sidebar and the center are always shown.
static bool* area_shown(u8 dock) { return dock == DOCK_RIGHT ? &s_lay.right : dock == DOCK_BOTTOM ? &s_lay.bottom : nullptr; }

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
    if (!strcmp(title, "Files")) return ICON_FOLDER;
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
    const f32 round = S(6.0f);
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

// Width of a card tab: icon + label, or the icon alone.
static f32 card_tab_w(const PanelReg* p, bool label, f32 fs, f32 pad) {
    return label ? px(text_width(g_fonts.bold, fs, p->title, nullptr) + fs * 1.3f + pad * 1.6f) : px(fs + pad * 1.6f);
}

// Tab header of a card (Material primary tabs: icon + label, accent indicator under the selected one). When the
// card is too narrow for all labels, the other tabs show only their icon (label in a tooltip), then the selected one
// too. Returns the tab clicked (or null).
static PanelReg* card_tabs(ImRect r, PanelReg** list, u32 n, PanelReg* active) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 pad = S(10.0f), gap = S(2.0f);
    const f32 avail = r.GetWidth() - pad * 1.2f;
    u32 mode = 0;                                   // 0 all labels, 1 only the selected one's, 2 icons only
    for (; mode < 2; ++mode) {
        f32 total = 0;
        for (u32 i = 0; i < n; ++i) total += card_tab_w(list[i], mode == 0 || (mode == 1 && list[i] == active), fs, pad) + gap;
        if (total - gap <= avail) break;
    }
    PanelReg* clicked = nullptr;
    dl->PushClipRect(r.Min, ImVec2(r.Max.x, r.Max.y + 1), true);
    f32 x = r.Min.x + pad * 0.6f;
    for (u32 i = 0; i < n; ++i) {
        PanelReg* p = list[i];
        const bool sel = p == active;
        const bool label = mode == 0 || (mode == 1 && sel);
        const f32 w = card_tab_w(p, label, fs, pad);
        const ImVec2 a(x, r.Min.y + S(5.0f)), b(x + w, r.Max.y - S(5.0f));
        ImGui::SetCursorScreenPos(a);
        ImGui::PushID(p->title);
        if (ImGui::InvisibleButton("##tab", ImVec2(b.x - a.x, b.y - a.y))) clicked = p;
        const bool hov = ImGui::IsItemHovered();
        if (!label) ui_item_tooltip("%s", p->title);
        ImGui::PopID();
        if (hov && !sel) ui_hot_rect(dl, a, b);       // no hover box: the tab lights up
        const ImU32 ink = col32(sel ? g_pal.on_surface : g_pal.on_surface_variant);
        const f32 cy = (a.y + b.y) * 0.5f;
        ui_icon(dl, ImVec2(a.x + pad * 0.8f + fs * 0.5f, cy), panel_icon(p->title), fs, sel ? col32(g_pal.primary) : ink);
        if (label)
            dl->AddText(sel ? g_fonts.bold : g_fonts.regular, fs, ImVec2(a.x + pad * 0.8f + fs * 1.3f, px(cy - fs * 0.5f) - 1), ink, p->title);
        if (sel) {
            const f32 ih = S(3.0f);
            dl->AddRectFilled(ImVec2(a.x + pad * 0.6f, r.Max.y - ih), ImVec2(b.x - pad * 0.6f, r.Max.y), col32(g_pal.primary), ih,
                              ImDrawFlags_RoundTop);
        }
        x = b.x + gap;
    }
    dl->PopClipRect();
    dl->AddLine(ImVec2(r.Min.x + 1, r.Max.y), ImVec2(r.Max.x - 1, r.Max.y), col32(g_pal.outline_variant));
    return clicked;
}

// ---- title bar ---------------------------------------------------------------------------------------------

static void hot_add(ImRect r) {
    if (s_hot.count < ARRAY_COUNT(s_hot.items)) s_hot.items[s_hot.count++] = r;
}

// The Overseer logo, "hub" (same shapes and numbers as tools/gen_logo.py, including its heavier variant below
// 48 px): a center disc, three satellites on an orbit broken around them, no tile. Shapes are in "mark units" (the
// unit square they were designed in, orbit around 0.5, 0.5); `unit` is that square in pixels.
static const f32 MARK_ORBIT_R = 0.29f;
static const f32 MARK_ANGLES[3] = { -45.0f, 75.0f, 190.0f };     // satellites, degrees clockwise from +x

namespace {
struct MarkShape {
    f32 t;                          // 0 at 16 px .. 1 from 48 px up (heavier strokes when small)
    f32 w, gap, core, rad[3];
    f32 from[3], to[3];             // orbit arcs (radians): broken around each satellite
};
}  // namespace

static MarkShape mark_shape(f32 unit) {
    MarkShape k;
    k.t = ImClamp((unit - 16.0f) / 32.0f, 0.0f, 1.0f);
    auto mix = [&k](f32 small, f32 large) { return small + (large - small) * k.t; };
    k.w = mix(0.085f, 0.042f);
    k.gap = mix(0.05f, 0.035f);
    k.core = mix(0.14f, 0.115f);
    k.rad[0] = mix(0.105f, 0.072f);
    k.rad[1] = mix(0.09f, 0.058f);
    k.rad[2] = mix(0.095f, 0.062f);
    f32 half[3];
    for (int i = 0; i < 3; ++i) half[i] = 2.0f * asinf((k.rad[i] + k.gap) / (2.0f * MARK_ORBIT_R));
    for (int i = 0; i < 3; ++i) {
        k.from[i] = MARK_ANGLES[i] * IM_PI / 180.0f + half[i];
        k.to[i] = (i < 2 ? MARK_ANGLES[i + 1] : MARK_ANGLES[0] + 360.0f) * IM_PI / 180.0f - half[(i + 1) % 3];
    }
    return k;
}

static ImVec2 mark_sat(int i) {
    const f32 r = MARK_ANGLES[i] * IM_PI / 180.0f;
    return ImVec2(0.5f + cosf(r) * MARK_ORBIT_R, 0.5f + sinf(r) * MARK_ORBIT_R);
}

// Bounding box of the shapes in mark units (the mark is not symmetric; gen_logo.py bounds() does the same).
static ImRect mark_bounds(const MarkShape& k) {
    ImRect bb(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (int i = 0; i < 3; ++i) {
        for (int s = 0; s <= 64; ++s) {
            const f32 a = k.from[i] + (k.to[i] - k.from[i]) * (f32)s / 64.0f, r = k.w * 0.5f;
            const ImVec2 p(0.5f + cosf(a) * MARK_ORBIT_R, 0.5f + sinf(a) * MARK_ORBIT_R);
            bb.Add(ImRect(p.x - r, p.y - r, p.x + r, p.y + r));
        }
        const ImVec2 p = mark_sat(i);
        bb.Add(ImRect(p.x - k.rad[i], p.y - k.rad[i], p.x + k.rad[i], p.y + k.rad[i]));
    }
    return bb;
}

// Draws the mark with its bounding box centered on `c`. Gradients run from the top left to the bottom right, each
// over the span given in mark units. The dark theme gets the icon's light grays; the light theme a dark-gray tint.
static void app_mark(ImDrawList* dl, ImVec2 c, f32 unit) {
    const MarkShape k = mark_shape(unit);
    const ImRect bb = mark_bounds(k);
    const ImVec2 o(px(c.x - bb.GetCenter().x * unit), px(c.y - bb.GetCenter().y * unit));     // mark unit origin
    const ImVec2 m(o.x + 0.5f * unit, o.y + 0.5f * unit);
    const bool dark = theme_is_dark();
    auto mix = [&k](f32 small, f32 large) { return small + (large - small) * k.t; };
    auto gray = [dark](f32 v) {
        const f32 l = dark ? v : 0x2C + (0xFF - v) * 0.55f;
        const u32 g = (u32)(l + 0.5f);
        return IM_COL32(g, g, g, 0xFF);
    };
    auto shade = [&](int v0, f32 from, f32 to, ImU32 c0, ImU32 c1) {
        ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, v0, dl->VtxBuffer.Size, ImVec2(o.x + from * unit, o.y + from * unit),
                                                      ImVec2(o.x + to * unit, o.y + to * unit), c0, c1);
    };
    int v0 = dl->VtxBuffer.Size;
    for (int i = 0; i < 3; ++i) {
        dl->PathArcTo(m, MARK_ORBIT_R * unit, k.from[i], k.to[i], 0);
        dl->PathStroke(IM_COL32_WHITE, k.w * unit);
    }
    shade(v0, 0.2f, 0.8f, gray(mix(0xE8, 0xD4)), gray(mix(0xA0, 0x73)));
    v0 = dl->VtxBuffer.Size;
    for (int i = 0; i < 3; ++i) {
        const ImVec2 p = mark_sat(i);
        dl->AddCircleFilled(ImVec2(o.x + p.x * unit, o.y + p.y * unit), k.rad[i] * unit, IM_COL32_WHITE);
    }
    shade(v0, 0.2f, 0.8f, gray(0xF5), gray(0xD4));
    v0 = dl->VtxBuffer.Size;
    dl->AddCircleFilled(m, k.core * unit, IM_COL32_WHITE);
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

// After a zoom change the title bar shows the level in a pill for a few seconds, then fades it out; never at 100 %.
static const f64 ZOOM_NOTE_HOLD = 2.5, ZOOM_NOTE_FADE = 0.4;
static f64 s_zoom_note_at = -1.0;   // ImGui time of the last zoom change (-1: none)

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
    s_zoom_note_at = ImGui::GetTime();
    app_wake_in(ZOOM_NOTE_HOLD);
}

// The terminal is a tab of the side panel: Ctrl+J shows it, or goes back to the tab shown before it.
static char s_tab_before_terminal[32];

static bool terminal_shown() {
    if (!s_lay.right) return false;
    PanelReg* list[8];
    PanelReg* active;
    area_panels(DOCK_RIGHT, list, ARRAY_COUNT(list), &active);
    return active && !strcmp(active->title, "Terminal");
}

static void toggle_terminal() {
    if (!terminal_shown()) {
        str_copy(s_tab_before_terminal, sizeof(s_tab_before_terminal), s_lay.right_tab);
        shell_reveal(panel_find("Terminal"));
        return;
    }
    PanelReg* back = s_tab_before_terminal[0] ? panel_find(s_tab_before_terminal) : nullptr;
    if (!back || back->dock != DOCK_RIGHT || !strcmp(back->title, "Terminal")) {
        back = nullptr;
        for (PanelReg* p = panel_first(); p && !back; p = p->next)
            if (p->dock == DOCK_RIGHT && p->open && strcmp(p->title, "Terminal")) back = p;
    }
    if (back) shell_reveal(back);
}

// Side panel (Browser / Changes / Files / Terminal): the title-bar button, View menu and Ctrl+Alt+B hide / show it.
static void toggle_side_panel() {
    s_lay.right = !s_lay.right;
    layout_changed();
}

// Shortcut shown for a floating window (View menu, palette).
static const char* floating_shortcut(const PanelReg* p) { return !strcmp(p->title, "Scratchpad") ? "Ctrl+Shift+S" : nullptr; }

static void set_theme(const char* id) {
    str_copy(g_config.theme, sizeof(g_config.theme), id);
    theme_set(g_config.theme);
    state_config_changed();
}

// View menu commands (app/palette.h: the menu draws them, the command palette lists them).
COMMAND_IF(cmd_find_in_chat, "View", "Find in chat\xE2\x80\xA6", "Ctrl+F", "search text transcript", chat_find_can_open) { chat_find_open_bar(); }
COMMAND(cmd_search_chats, "View", "Search all chats\xE2\x80\xA6", "Ctrl+Shift+F", "find history sessions transcripts") { chat_search_ui_open(); }
COMMAND(cmd_zoom_in, "View", "Zoom in", "Ctrl+=", "bigger larger interface scale") { zoom_step(1); }
COMMAND(cmd_zoom_out, "View", "Zoom out", "Ctrl+-", "smaller interface scale") { zoom_step(-1); }
COMMAND(cmd_zoom_reset, "View", "Reset zoom", "Ctrl+0", "interface scale 100 default") { zoom_step(0); }
COMMAND(cmd_toggle_side, "View", "Toggle side panel", "Ctrl+Alt+B", "hide show right sidebar browser changes files terminal") {
    toggle_side_panel();
}
COMMAND(cmd_reset_layout, "View", "Reset layout", nullptr, "panels sizes splitters sidebar default") { shell_reset_layout(); }
COMMAND(cmd_exit, "File", "Exit", nullptr, "quit close overseer") { quit_request(); }

static void view_menu() {
    if (!ImGui::BeginMenu("View")) return;
    // Side panel tabs (Browser, Changes, Files, Terminal), the shown one checked. Hook items come above (the command
    // palette, harness_ui's "Harness agents…", each with a separator).
    PanelReg* list[8];
    PanelReg* active;
    area_panels(DOCK_RIGHT, list, ARRAY_COUNT(list), &active);
    menu_command(&cmd_toggle_side_cmd, "Side panel", s_lay.right);
    for (PanelReg* p = panel_first(); p; p = p->next) {
        if (p->dock != DOCK_RIGHT) continue;
        const bool term = !strcmp(p->title, "Terminal");
        ImGui::PushID(p);
        if (ImGui::MenuItem(p->title, term ? "Ctrl+J" : nullptr, s_lay.right && p == active)) {
            if (term) toggle_terminal();
            else shell_reveal(p);
        }
        ImGui::PopID();
    }
    // Floating windows (Scratchpad): checked while open, the item toggles them.
    ImGui::Separator();
    for (PanelReg* p = panel_first(); p; p = p->next) {
        if (p->dock != DOCK_FLOATING) continue;
        ImGui::PushID(p);
        if (ImGui::MenuItem(p->title, floating_shortcut(p), p->open)) p->open = !p->open;
        ImGui::PopID();
    }
    ImGui::Separator();
    MENU_COMMAND(cmd_find_in_chat);
    MENU_COMMAND(cmd_search_chats);
    ImGui::Separator();
    if (ImGui::BeginMenu("Theme")) {
        for (u32 i = 0; i < theme_count(); ++i)
            if (ImGui::MenuItem(theme_name(i), nullptr, str_ieq(theme_id(i), g_config.theme))) set_theme(theme_id(i));
        ImGui::EndMenu();
    }
    MENU_COMMAND(cmd_zoom_in);
    MENU_COMMAND(cmd_zoom_out);
    char reset[48];
    snprintf(reset, sizeof(reset), "Reset zoom (%d %%)###reset_zoom", (int)(g_config.ui_zoom * 100.0f + 0.5f));
    menu_command(&cmd_zoom_reset_cmd, reset);
    ImGui::Separator();
    MENU_COMMAND(cmd_reset_layout);
    ImGui::EndMenu();
}

// Palette rows for what the View menu lists from state: side panel tabs, floating windows, themes.
static void run_panel(const PaletteItem* it) {
    PanelReg* p = panel_find(it->b);
    if (!p) return;
    if (p->dock == DOCK_FLOATING) p->open = !p->open;
    else if (!strcmp(p->title, "Terminal")) toggle_terminal();
    else shell_reveal(p);
}

static void run_theme(const PaletteItem* it) { set_theme(it->a); }

PALETTE_SOURCE(shell_palette) {
    for (PanelReg* p = panel_first(); p; p = p->next) {
        if (p->dock != DOCK_RIGHT && p->dock != DOCK_FLOATING) continue;
        char label[96];
        const bool term = !strcmp(p->title, "Terminal");
        if (p->dock == DOCK_FLOATING) snprintf(label, sizeof(label), "%s %s", p->open ? "Close" : "Open", p->title);
        else if (term) snprintf(label, sizeof(label), "Toggle %s", p->title);
        else snprintf(label, sizeof(label), "Show %s", p->title);
        PaletteItem* it = palette_add(out, PAL_VIEW, label, run_panel);
        if (!it) return;
        str_copy(it->detail, sizeof(it->detail), p->dock == DOCK_FLOATING ? "View \xC2\xB7 window" : "View \xC2\xB7 side panel");
        str_copy(it->b, sizeof(it->b), p->title);
        const char* key = p->dock == DOCK_FLOATING ? floating_shortcut(p) : term ? "Ctrl+J" : nullptr;
        if (key) str_copy(it->shortcut, sizeof(it->shortcut), key);
        it->keywords = "panel tab";
    }
    for (u32 i = 0; i < theme_count(); ++i) {
        char label[96];
        snprintf(label, sizeof(label), "Theme: %s", theme_name(i));
        PaletteItem* it = palette_add(out, PAL_VIEW, label, run_theme);
        if (!it) return;
        str_copy(it->detail, sizeof(it->detail), str_ieq(theme_id(i), g_config.theme) ? "View \xC2\xB7 current" : "View");
        str_copy(it->a, sizeof(it->a), theme_id(i));
        it->icon = ICON_SUN;
        it->keywords = "color dark light appearance";
    }
}

// A menu bar label: no box, the text lights up (full ink) while hovered or open. Submitting the labels first also
// fixes their order (File, View, Help); hooks then append to them by the same label.
static void menu_label(const char* label) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImGuiID id = ImGui::GetID(label);     // = BeginMenu's id and its selectable's
    const bool lit = g.HoveredIdPreviousFrame == id || ImGui::IsPopupOpen(id, ImGuiPopupFlags_None);
    const ImVec4 none(0, 0, 0, 0);
    ImGui::PushStyleColor(ImGuiCol_Header, none);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, none);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, none);
    ImGui::PushStyleColor(ImGuiCol_Text, lit ? g_pal.on_surface : g_pal.on_surface_variant);
    if (ImGui::BeginMenu(label)) ImGui::EndMenu();
    ImGui::PopStyleColor(4);
}

// Item spacing of the menu bar window (sets where its first item starts) and of the labels in it.
static f32 menu_bar_spacing() { return S(4.0f); }
static f32 menu_label_spacing() { return S(8.0f); }

// Where the first label's text starts, relative to the menu bar window (BeginMenuBar + BeginMenu offsets).
static f32 menu_text_offset() { return menu_bar_spacing() + IM_TRUNC(menu_label_spacing() * 0.5f); }

// Menus in their own window (a menu bar), so HOOK_MENU hooks keep using ImGui::BeginMenu("File") and merge.
// text_x: where the "File" text starts. Returns the end of the last menu.
static f32 menus(f32 text_x, f32 title_h) {
    const f32 fs = ImGui::GetFontSize();
    const ImVec2 fp(S(8.0f), fmaxf(1.0f, px((title_h - fs) * 0.5f - S(4.0f))));
    const f32 bar_h = fs + fp.y * 2.0f;
    const ImVec2 pos(text_x - menu_text_offset(), 0.0f);
    ImGui::SetNextWindowPos(ImVec2(pos.x, px(pos.y + (title_h - bar_h) * 0.5f)));
    ImGui::SetNextWindowSize(ImVec2(fs * 24.0f, bar_h));     // room for hook menus; drag area starts after the last one
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, fp);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(menu_bar_spacing(), S(6.0f)));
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
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(menu_label_spacing(), S(6.0f)));
        ImGui::PopStyleColor();
        // Labels first; hooks append to the menus (same label = same menu), File > Exit comes last.
        menu_label("File");
        menu_label("View");
        menu_label("Help");
        hooks_run(HOOK_MENU);
        if (ImGui::BeginMenu("File")) {
            ImGui::Separator();
            MENU_COMMAND(cmd_exit);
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
    s_hot.count = 0;
    s_hot.height = th;
    HWND hwnd = (HWND)app_hwnd();

    // The mark: centered vertically by its bounding box, with the space above / below it also to its left and up to
    // the "File" text.
    const f32 unit = px(th * 0.74f);
    const ImRect mb = mark_bounds(mark_shape(unit));
    const f32 mw = mb.GetWidth() * unit, inset = px((th - mb.GetHeight() * unit) * 0.5f);
    app_mark(dl, ImVec2(inset + mw * 0.5f, th * 0.5f), unit);
    const f32 menus_end = menus(px(inset * 2.0f + mw), th);

    // Right: caption buttons, then the theme switch.
    const f32 cw = S(46.0f);
    const bool zoomed = IsZoomed(hwnd) != 0;
    ImRect rc(w - cw, 0, w, th), rm(w - 2 * cw, 0, w - cw, th), rn(w - 3 * cw, 0, w - 2 * cw, th);
    if (caption_button("##close", ICON_WIN_CLOSE, rc, true)) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    caption_button("##max", zoomed ? ICON_WIN_RESTORE : ICON_WIN_MAXIMIZE, rm, false);     // clicks arrive as HTMAXBUTTON
    if (caption_button("##min", ICON_WIN_MINIMIZE, rn, false)) ShowWindow(hwnd, SW_MINIMIZE);
    hot_add(rc);
    hot_add(rn);
    s_hot.max_btn = rm;

    // Left of the caption buttons: the side panel toggle.
    const f32 bs = px(th * 0.8f), by = px((th - bs) * 0.5f);
    const ImRect rt(rn.Min.x - S(6.0f) - bs, by, rn.Min.x - S(6.0f), by + bs);
    ImGui::SetCursorScreenPos(rt.Min);
    if (ui_icon_button("##side_panel", ICON_DOCK_RIGHT, s_lay.right ? "Hide side panel (Ctrl+Alt+B)" : "Show side panel (Ctrl+Alt+B)", bs))
        toggle_side_panel();
    hot_add(rt);

    // Right of breadcrumb, left of the toggle: tasks indicator + dropdown, then the fading zoom pill.
    f32 x = rt.Min.x;
    ImRect tr(0, 0, 0, 0);
    x = tasks_header_draw(x, th, &tr);
    if (tr.Max.x > tr.Min.x) hot_add(tr);

    // The zoom level after it changed (not at 100 %): held, then faded out.
    const int zoom_pct = (int)(g_config.ui_zoom * 100.0f + 0.5f);
    const f64 note_age = ImGui::GetTime() - s_zoom_note_at;
    if (s_zoom_note_at >= 0.0 && zoom_pct != 100 && note_age < ZOOM_NOTE_HOLD + ZOOM_NOTE_FADE) {
        const f32 alpha = note_age < ZOOM_NOTE_HOLD ? 1.0f : 1.0f - (f32)((note_age - ZOOM_NOTE_HOLD) / ZOOM_NOTE_FADE);
        app_wake_in(note_age < ZOOM_NOTE_HOLD ? ZOOM_NOTE_HOLD - note_age : 1.0 / 60.0);
        char z[16];
        snprintf(z, sizeof(z), "%d %%", zoom_pct);
        const f32 zw = text_width(g_fonts.bold, fs, z, nullptr) + S(16.0f), zh = px(fs * 1.6f);
        const ImVec2 za(x - S(10.0f) - zw, px((th - zh) * 0.5f));
        dl->AddRectFilled(za, ImVec2(za.x + zw, za.y + zh), col32(g_pal.primary_container, alpha), ImGui::GetStyle().FrameRounding);
        dl->AddText(g_fonts.bold, fs, ImVec2(za.x + S(8.0f), px(za.y + (zh - fs) * 0.5f) - 1), col32(g_pal.on_primary_container, alpha), z);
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
        else if (io.KeyShift && !browser_has_keyboard() && !first_run_is_open() && ImGui::IsKeyPressed(ImGuiKey_F, false))
            chat_search_ui_open();
        else if (io.KeyShift && !browser_has_keyboard() && !first_run_is_open() && ImGui::IsKeyPressed(ImGuiKey_S, false))
            scratchpad_toggle();
        else if (io.KeyShift && !browser_has_keyboard() && !first_run_is_open() && ImGui::IsKeyPressed(ImGuiKey_P, false))
            palette_toggle();
    }
    if (io.KeyAlt && !io.KeyShift && !browser_has_keyboard() && !first_run_is_open() && ImGui::IsKeyPressed(ImGuiKey_B, false))
        toggle_side_panel();
    if (io.KeyShift || io.KeyAlt) return;
    if (ImGui::IsKeyPressed(ImGuiKey_J, false) || ImGui::IsKeyPressed(ImGuiKey_GraveAccent, false)) toggle_terminal();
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
    const bool show_l = nl != 0, show_r = s_lay.right && nr != 0, show_b = s_lay.bottom && nb;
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
        if (PanelReg* t = card_tabs(ImRect(right_r.Min.x, right_r.Min.y, right_r.Max.x, right_r.Min.y + hh), right, nr, right_a)) {
            right_a = t;
            str_copy(s_lay.right_tab, sizeof(s_lay.right_tab), t->title);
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
