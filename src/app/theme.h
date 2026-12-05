#pragma once
// UI theme: Material 3 style tonal palette (Light / Dark / Follow Windows), the ImGui style built from it, and the
// fonts (Inter + Segoe Fluent Icons merged, Cascadia Mono). Panels read g_fonts / g_pal; icons are in app/icons.h.
#include "zc/types.h"
#include "imgui.h"

struct ThemeFonts {
    ImFont* regular;    // Inter Regular (embedded), Segoe UI fallback; + icons (app/icons.h)
    ImFont* bold;       // Inter Medium (embedded), Segoe UI Semibold / regular fallback; + icons
    ImFont* mono;       // Cascadia Mono, Consolas fallback (+ merged symbol / emoji fallbacks)
};
extern ThemeFonts g_fonts;

// Tonal roles, lowest to highest: page (app background: title bar, sidebar) < surface (cards) < container (fields,
// rows inside cards) < container_high (menus, popups, composer).
struct Palette {
    ImVec4 page;                // app background: title bar, sidebar, gaps between cards
    ImVec4 surface;             // cards (chat, side panels), dialogs
    ImVec4 on_surface, on_surface_variant;
    ImVec4 outline;             // strong lines (checkbox outlines, focus)
    ImVec4 outline_variant;     // card borders, separators
    ImVec4 primary, on_primary; // accent: filled buttons, selection, links
    ImVec4 primary_container, on_primary_container;   // tonal accent fills (selected rows, chips)
    ImVec4 error, warn, ok;
    ImVec4 container;           // fields, tool rows, raised areas inside a card
    ImVec4 container_high;      // popups / menus / composer
    ImVec4 code_bg;             // code blocks / inline code
    ImVec4 bubble;              // user message bubble
    ImVec4 scrim;               // modal dim
    ImVec4 shadow;              // popup / dialog shadow color (alpha = strength)
    ImVec4 syntax[16];          // indexed by HlClass (text/highlight.h)
};
extern Palette g_pal;

void theme_load_fonts();
void theme_apply_style(f32 dpi_scale);
// Applies the current theme's style and colors to the current ImGuiContext (for secondary OS windows) without
// modifying the main window's theme_scale().
void theme_apply_context_style(f32 dpi_scale, f32 font_size);
u32 theme_count();
const char* theme_id(u32 i);            // "system", "light", "dark"
const char* theme_name(u32 i);          // "Follow Windows", "Light", "Dark"
void theme_set(const char* id);         // unknown → "system"; takes effect between frames
bool theme_take_change();               // true once after the effective theme changed
void theme_system_changed();            // WM_SETTINGCHANGE "ImmersiveColorSet"
bool theme_is_dark();
void theme_bg_rgb(f32 out[3]);          // page color (clear color / title bar)
void theme_text_rgb(f32 out[3]);        // title bar text
void theme_help(const char* text);      // tooltip for the item just drawn

f32 theme_scale();                      // UI scale in use: DPI scale × interface zoom
// Interface zoom (1 = 100 %, clamped 0.5 .. 3): scales every size and font on top of the DPI; between frames.
void theme_set_zoom(f32 zoom);
// Zoom levels offered by Ctrl+= / Ctrl+- and Settings, ascending.
const f32* theme_zoom_steps(u32* count);
f32 theme_zoom();
ImVec4 theme_mix(ImVec4 a, ImVec4 b, f32 t);
// State layers (Material): `base` with on_surface (or `ink`) laid over at hover 8 % / pressed 12 %.
ImVec4 theme_hover(ImVec4 base);
ImVec4 theme_pressed(ImVec4 base);
// "Hot" marker: hovered rows / menu items / tabs get no hover box. Their hover color (ImGuiCol_HeaderHovered,
// HeaderActive, TabHovered; ui_hot_rect for custom rows) is this invisible marker, and after the frame the text and
// icons inside a marked rect light up (dim → on_surface, on_surface → primary; ui_widgets_hover.cpp).
constexpr ImU32 THEME_HOT_RGB = 0x0002FE01;            // ImU32 (ABGR) without alpha: R 1, G 254, B 2
constexpr ImU32 THEME_HOT_SEL_RGB = 0x0003FD01;        // the same on a selected row: repainted with ImGuiCol_Header
ImVec4 theme_hot();
ImVec4 theme_hot_selected();
