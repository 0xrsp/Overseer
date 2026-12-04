#pragma once
// UI theme (ImGui style, fonts, palette) from sane-win-term / peregrine-decomp: Follow Windows / Light / Dark.
// Panels read g_fonts / g_pal.
#include "core/types.h"
#include "imgui.h"

struct ThemeFonts {
    ImFont* regular;    // Inter Regular (embedded), Segoe UI fallback
    ImFont* bold;       // Inter Medium (embedded), Segoe UI Semibold / regular fallback
    ImFont* mono;       // Cascadia Mono, Consolas fallback (+ merged symbol / emoji fallbacks)
};
extern ThemeFonts g_fonts;

struct Palette {
    ImVec4 page;                // window background behind the tab bar
    ImVec4 surface;             // popups / settings window
    ImVec4 on_surface, on_surface_variant;
    ImVec4 outline;
    ImVec4 primary, on_primary; // accent
    ImVec4 error, warn, ok;
    ImVec4 container;           // input frames, raised areas
    ImVec4 outline_variant;     // decorative lines (separators)
    ImVec4 primary_container;   // selected rows, subtle accent fills
    ImVec4 code_bg;             // code blocks / inline code
    ImVec4 bubble;              // user message bubble
    ImVec4 syntax[16];          // indexed by HlClass (text/highlight.h)
};
extern Palette g_pal;

void theme_load_fonts();
void theme_apply_style(f32 dpi_scale);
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

f32 theme_scale();                      // DPI scale last passed to theme_apply_style
ImVec4 theme_mix(ImVec4 a, ImVec4 b, f32 t);
