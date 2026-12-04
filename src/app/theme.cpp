// UI theme: Follow Windows / Light / Dark, trimmed from peregrine-decomp's theme.cpp (neutral grays, one blue
// accent, 1 px outlines, small radii) + the fonts (Inter embedded, Cascadia Mono / Consolas with merged fallbacks).
#include "app/theme.h"
#include "app/panel.h"
#include "app/app.h"
#include "app/ui_widgets.h"
#include "app/font_dwrite.h"
#include "text/font_fallback.h"
#include <windows.h>
#include <math.h>
#include <string.h>

ThemeFonts g_fonts;
Palette g_pal;

static f32 s_scale = 1.0f;          // DPI × zoom
static f32 s_zoom = 1.0f;

static constexpr ImVec4 rgb(u32 hex, f32 a = 1.0f) {
    return ImVec4(((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f, (hex & 0xFF) / 255.0f, a);
}

ImVec4 theme_mix(ImVec4 a, ImVec4 b, f32 t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

static ImVec4 alpha(ImVec4 c, f32 a) { return ImVec4(c.x, c.y, c.z, a); }

ImVec4 theme_hover(ImVec4 base) { return theme_mix(base, ImVec4(g_pal.on_surface.x, g_pal.on_surface.y, g_pal.on_surface.z, base.w), 0.08f); }
ImVec4 theme_pressed(ImVec4 base) { return theme_mix(base, ImVec4(g_pal.on_surface.x, g_pal.on_surface.y, g_pal.on_surface.z, base.w), 0.14f); }
ImVec4 theme_hot() { return ImVec4(1.0f / 255.0f, 254.0f / 255.0f, 2.0f / 255.0f, 1.0f / 255.0f); }
ImVec4 theme_hot_selected() { return ImVec4(1.0f / 255.0f, 253.0f / 255.0f, 3.0f / 255.0f, 1.0f / 255.0f); }

// ---- theme table ---------------------------------------------------------------------------------------
// Material 3 style tonal roles as 0xRRGGBB (neutral grays, Google-blue accent):
//   page     app background (title bar, sidebar)     line     card borders, separators
//   card     cards (chat, side panels, dialogs)      border   strong outlines
//   field    fields / rows inside cards              high     menus, popups, composer
//   text / dim  body and secondary text; primary + primary container (tonal fills); ok / warn / error
namespace {
struct ThemeDef {
    const char* name;
    const char* id;
    bool dark;
    u32 page, card, field, high, line, border, text, dim, primary, on_primary, prim_cont, on_prim_cont, ok, warn, error;
};
}  // namespace

static const ThemeDef THEMES[] = {
    { "Light", "light", false, 0xEDF0F4, 0xFFFFFF, 0xF1F3F6, 0xFFFFFF, 0xDDE1E7, 0x8E9299, 0x1B1C1F, 0x5C6068,
      0x0B57D0, 0xFFFFFF, 0xD7E4FB, 0x0A2A66, 0x17803D, 0x996000, 0xC5221F },
    { "Dark", "dark", true, 0x131416, 0x1C1D20, 0x26272B, 0x2B2C31, 0x2E3035, 0x62666E, 0xE3E3E6, 0x9CA0A8,
      0xA8C7FA, 0x0A2A66, 0x24395E, 0xD7E4FB, 0x6DD58C, 0xF2C14E, 0xF28B82 },
};
enum : u32 { ROW_LIGHT, ROW_DARK };

// Code colors by HlClass: text, keyword, type, string, comment, number, punct, function, preproc, tag, attr,
// variable, added, removed, meta, heading (0 = derived in make_palette).
static const u32 SYNTAX_LIGHT[16] = { 0, 0xA626A4, 0xB5650A, 0x3F8A3A, 0x8C8F96, 0x986801, 0, 0x2F62D9,
                                      0xC0392B, 0xC0392B, 0x0E7C9E, 0xC0392B, 0, 0, 0, 0 };
static const u32 SYNTAX_DARK[16] = { 0, 0xC792EA, 0xE5C07B, 0x98C379, 0x7F848E, 0xD19A66, 0, 0x61AFEF,
                                     0xE06C75, 0xE06C75, 0x56B6C2, 0xE06C75, 0, 0, 0, 0 };

static f32 luminance(ImVec4 c) {     // WCAG relative luminance
    auto lin = [](f32 v) { return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * lin(c.x) + 0.7152f * lin(c.y) + 0.0722f * lin(c.z);
}
static f32 contrast(ImVec4 a, ImVec4 b) {
    const f32 la = luminance(a), lb = luminance(b);
    return la > lb ? (la + 0.05f) / (lb + 0.05f) : (lb + 0.05f) / (la + 0.05f);
}

static Palette make_palette(const ThemeDef* d) {
    Palette p;
    p.page = rgb(d->page);
    p.surface = rgb(d->card);
    p.container = rgb(d->field);
    p.container_high = rgb(d->high);
    p.on_surface = rgb(d->text);
    p.on_surface_variant = rgb(d->dim);
    p.outline = rgb(d->border);
    p.outline_variant = rgb(d->line);
    p.primary = rgb(d->primary);
    p.on_primary = rgb(d->on_primary);
    if (contrast(p.on_primary, p.primary) < 3.0f)
        p.on_primary = contrast(p.surface, p.primary) >= contrast(p.on_surface, p.primary) ? p.surface : p.on_surface;
    p.primary_container = rgb(d->prim_cont);
    p.on_primary_container = rgb(d->on_prim_cont);
    p.ok = rgb(d->ok);
    p.warn = rgb(d->warn);
    p.error = rgb(d->error);
    p.code_bg = d->dark ? theme_mix(p.page, p.surface, 0.5f) : theme_mix(p.container, p.page, 0.35f);
    p.bubble = d->dark ? theme_mix(p.container, p.primary, 0.06f) : theme_mix(p.container, p.primary, 0.04f);
    p.scrim = ImVec4(0, 0, 0, d->dark ? 0.55f : 0.32f);
    p.shadow = ImVec4(0, 0, 0, d->dark ? 0.55f : 0.16f);
    const u32* syn = d->dark ? SYNTAX_DARK : SYNTAX_LIGHT;
    for (u32 i = 0; i < 16; ++i) p.syntax[i] = syn[i] ? rgb(syn[i]) : p.on_surface;
    p.syntax[6] = theme_mix(p.on_surface, p.on_surface_variant, 0.6f);     // punctuation
    p.syntax[12] = p.ok;                                                    // diff added
    p.syntax[13] = p.error;                                                 // diff removed
    p.syntax[14] = p.on_surface_variant;                                    // meta
    p.syntax[15] = p.primary;                                               // headings
    return p;
}

// ---- theme choice --------------------------------------------------------------------------------------

enum : u32 { MODE_SYSTEM, MODE_LIGHT, MODE_DARK, MODE_COUNT };
static const char* const MODE_IDS[MODE_COUNT] = { "system", "light", "dark" };
static const char* const MODE_NAMES[MODE_COUNT] = { "Follow Windows", "Light", "Dark" };

static u32 s_mode = MODE_SYSTEM;
static u32 s_cur = ROW_DARK;            // effective row in THEMES
static bool s_changed = false;

// Windows "Choose your app mode" (Settings > Personalization > Colors). Missing value = light.
static bool system_prefers_dark() {
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

static u32 row_of(u32 mode) {
    if (mode == MODE_SYSTEM) return system_prefers_dark() ? ROW_DARK : ROW_LIGHT;
    return mode == MODE_LIGHT ? ROW_LIGHT : ROW_DARK;
}

static void set_current(u32 row) {
    if (row != s_cur) { s_cur = row; s_changed = true; }
}

u32 theme_count() { return MODE_COUNT; }
const char* theme_id(u32 i) { return i < MODE_COUNT ? MODE_IDS[i] : "system"; }
const char* theme_name(u32 i) { return i < MODE_COUNT ? MODE_NAMES[i] : "?"; }

void theme_set(const char* id) {
    s_mode = MODE_SYSTEM;
    for (u32 i = 0; id && i < MODE_COUNT; ++i)
        if (!_stricmp(id, MODE_IDS[i])) s_mode = i;
    set_current(row_of(s_mode));
}

void theme_system_changed() {
    if (s_mode == MODE_SYSTEM) set_current(row_of(MODE_SYSTEM));
}

bool theme_take_change() {
    const bool c = s_changed;
    s_changed = false;
    return c;
}

bool theme_is_dark() { return THEMES[s_cur].dark; }

static void to_rgb(u32 hex, f32 out[3]) {
    const ImVec4 c = rgb(hex);
    out[0] = c.x;
    out[1] = c.y;
    out[2] = c.z;
}
void theme_bg_rgb(f32 out[3]) { to_rgb(THEMES[s_cur].page, out); }
void theme_text_rgb(f32 out[3]) { to_rgb(THEMES[s_cur].text, out); }
f32 theme_scale() { return s_scale; }
f32 theme_zoom() { return s_zoom; }

static const f32 ZOOM_STEPS[] = { 0.5f, 0.67f, 0.75f, 0.8f, 0.9f, 1.0f, 1.1f, 1.2f, 1.3f, 1.4f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f };

const f32* theme_zoom_steps(u32* count) {
    *count = ARRAY_COUNT(ZOOM_STEPS);
    return ZOOM_STEPS;
}

void theme_set_zoom(f32 zoom) {
    if (!(zoom >= 0.5f)) zoom = 0.5f;       // also NaN
    if (zoom > 3.0f) zoom = 3.0f;
    if (zoom != s_zoom) {
        s_zoom = zoom;
        s_changed = true;
    }
}

// ---- fonts ---------------------------------------------------------------------------------------------

// Sharp text: rasterize at the exact pixel size, no oversampling, glyph advances snapped to pixels. The font data
// is never owned by the atlas: it is the embedded resource or a read-only mapping of the font file. Main fonts leave
// emoji (and the symbol blocks around them) to the fallback, which draws them in color.
static ImFontConfig sharp_config(bool merge) {
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;
    cfg.OversampleH = 1;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = true;
    cfg.MergeMode = merge;
    if (!merge) cfg.GlyphExcludeRanges = (const ImWchar*)fallback_main_exclude_ranges();
    return cfg;
}

namespace {
struct MappedFont {
    const wchar_t* file;
    void* data;
    u32 size;
    bool tried;
};
}  // namespace

// %WINDIR%\Fonts files mapped read-only on first use; kept for the process lifetime (the atlas references them,
// and glyphs are baked lazily). Shared by the UI and mono fonts.
static MappedFont s_files[] = {
    { L"CascadiaMono.ttf" }, { L"consola.ttf" }, { L"segoeui.ttf" }, { L"seguisb.ttf" }, { L"SegoeIcons.ttf" }, { L"segmdl2.ttf" },
};

static MappedFont* map_font(const wchar_t* file) {
    MappedFont* m = nullptr;
    for (MappedFont& f : s_files)
        if (!wcscmp(f.file, file)) m = &f;
    if (!m) return nullptr;
    if (!m->tried) {
        m->tried = true;
        wchar_t path[MAX_PATH];
        const UINT n = GetWindowsDirectoryW(path, MAX_PATH);
        if (n == 0 || n >= MAX_PATH || wcscat_s(path, L"\\Fonts\\") || wcscat_s(path, file)) return nullptr;
        HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return nullptr;
        LARGE_INTEGER size = {};
        if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < 0x7FFFFFFF) {
            if (HANDLE map = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
                m->data = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
                if (m->data) m->size = (u32)size.QuadPart;
                CloseHandle(map);   // the view keeps the mapping alive
            }
        }
        CloseHandle(h);
    }
    return m->data ? m : nullptr;
}

// Reference size of the main fonts: merged sources' GlyphOffset is in pixels at this size and scales with the size the
// font is used at (ImGui 1.92 dynamic fonts). The fonts themselves are baked at whatever size they're used.
static constexpr f32 FONT_REF_SIZE = 100.0f;

static ImFont* add_file_font(const wchar_t* file, bool merge) {
    MappedFont* m = map_font(file);
    if (!m) return nullptr;
    ImFontConfig cfg = sharp_config(merge);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(m->data, (int)m->size, merge ? 0.0f : FONT_REF_SIZE, &cfg);
}

// Everything the main font (and the icons) lack: one DirectWrite source (app/font_dwrite.h) that picks the best
// installed font per code point (color emoji, CJK by script, symbols, any other script) and rasterizes lazily.
static void add_fallbacks(u32 weight) { font_dwrite_add_fallback(weight); }

static ImFont* add_embedded_font(const wchar_t* name) {
    HMODULE m = (HMODULE)app_module();      // ade.dll (src/app/gui.rc)
    HRSRC res = FindResourceW(m, name, MAKEINTRESOURCEW(10));    // 10 = RT_RCDATA
    if (!res) return nullptr;
    HGLOBAL h = LoadResource(m, res);
    const DWORD size = SizeofResource(m, res);
    void* data = h ? LockResource(h) : nullptr;
    if (!data || !size) return nullptr;
    ImFontConfig cfg = sharp_config(false);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data, (int)size, FONT_REF_SIZE, &cfg);
}

// Icons (app/icons.h): Segoe Fluent Icons (Windows 11) → Segoe MDL2 Assets (Windows 10), merged into the UI fonts
// for the private-use range only, so labels can mix text and icons. Same code points in both fonts.
static const ImWchar ICON_RANGES[] = { 0xE700, 0xF8FF, 0 };

static void add_icons() {
    static const wchar_t* const FILES[] = { L"SegoeIcons.ttf", L"segmdl2.ttf" };
    for (const wchar_t* file : FILES) {
        MappedFont* m = map_font(file);
        if (!m) continue;
        ImFontConfig cfg = sharp_config(true);
        cfg.GlyphRanges = ICON_RANGES;
        // Icons fill their em box and sit high: a bit smaller, and lowered so inline icons center on the cap height.
        cfg.ExtraSizeScale = 0.9f;
        cfg.GlyphOffset = ImVec2(0.0f, 0.165f * FONT_REF_SIZE);
        // The offset needs a reference size (ImGui asserts otherwise): the main fonts', so the scale stays 1.
        ImGui::GetIO().Fonts->AddFontFromMemoryTTF(m->data, (int)m->size, FONT_REF_SIZE, &cfg);
        return;
    }
}

void theme_load_fonts() {
    // UI: Inter (embedded) → Segoe UI, + icons + the fallbacks (emoji, CJK, symbols, ...).
    g_fonts.regular = add_embedded_font(L"ADE_FONT_INTER");
    if (!g_fonts.regular) g_fonts.regular = add_file_font(L"segoeui.ttf", false);
    if (g_fonts.regular) {
        add_icons();
        add_fallbacks(400);
    }
    // Emphasis (markdown bold, headings): Inter Medium -> Segoe UI Semibold, fallbacks in semibold.
    g_fonts.bold = add_embedded_font(L"ADE_FONT_INTER_MEDIUM");
    if (!g_fonts.bold) g_fonts.bold = add_file_font(L"seguisb.ttf", false);
    if (g_fonts.bold) {
        add_icons();
        add_fallbacks(600);
    }
    // Terminal: Cascadia Mono → Consolas, + the same fallbacks. Merged sources are only consulted for glyphs the
    // mono font lacks; term_view centers every glyph on its cells (wide ones scaled down to fit).
    g_fonts.mono = add_file_font(L"CascadiaMono.ttf", false);
    if (!g_fonts.mono) g_fonts.mono = add_file_font(L"consola.ttf", false);
    if (g_fonts.mono) add_fallbacks(400);
    if (!g_fonts.regular) g_fonts.regular = ImGui::GetIO().Fonts->AddFontDefault();
    if (!g_fonts.mono) g_fonts.mono = g_fonts.regular;
    if (!g_fonts.bold) g_fonts.bold = g_fonts.regular;
}

// ---- style ---------------------------------------------------------------------------------------------

void theme_apply_style(f32 dpi_scale) {
    const f32 scale = dpi_scale * s_zoom;
    s_scale = scale;
    g_pal = make_palette(&THEMES[s_cur]);
    const Palette& p = g_pal;

    ImGuiStyle& s = ImGui::GetStyle();
    const f32 font_scale_main = s.FontScaleMain;
    s = ImGuiStyle();
    // Compact Material: filled fields without outlines, tonal buttons, pill tabs, generous radii, thin scrollbars.
    s.WindowPadding = ImVec2(12, 10);
    s.FramePadding = ImVec2(9, 4);
    s.ItemSpacing = ImVec2(8, 6);
    s.ItemInnerSpacing = ImVec2(6, 4);
    s.CellPadding = ImVec2(8, 3);
    s.IndentSpacing = 16;
    s.ScrollbarSize = 0;        // no gutter: overlay bars drawn by ui_widgets_scroll.cpp
    s.ScrollbarPadding = 0;
    s.GrabMinSize = 14;
    s.TabBarOverlineSize = 0;
    s.TabBarBorderSize = 0;
    s.TabMinWidthShrink = 80;
    s.WindowRounding = 12;
    s.ChildRounding = 8;
    s.FrameRounding = 7;
    s.PopupRounding = 10;
    s.ScrollbarRounding = 9;
    s.GrabRounding = 7;
    s.TabRounding = 7;
    s.WindowBorderSize = 1;
    s.ChildBorderSize = 1;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 0;
    s.TabBorderSize = 0;
    s.TabCloseButtonMinWidthSelected = -1.0f;       // × always on the selected tab, on the others while hovered
    s.TabCloseButtonMinWidthUnselected = 0.0f;
    s.SeparatorTextBorderSize = 1;
    s.SeparatorTextPadding = ImVec2(0, 6);
    s.DisabledAlpha = 0.42f;
    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    s.WindowMenuButtonPosition = ImGuiDir_None;     // no collapse arrow on dialog title bars
    s.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    s.MenuItemRounding = 6;
    s.SelectableRounding = 6;
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
    s.FontScaleMain = font_scale_main;
    s.FontSizeBase = roundf(15.0f * scale) / scale;    // whole-pixel body text (15 px at 100 %; Settings scales it)

    ImVec4* c = s.Colors;
    const ImVec4 none = { 0, 0, 0, 0 };
    const ImVec4 t = p.on_surface;
    const bool dark = theme_is_dark();
    c[ImGuiCol_Text] = p.on_surface;
    c[ImGuiCol_TextDisabled] = p.on_surface_variant;
    c[ImGuiCol_WindowBg] = p.surface;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_PopupBg] = p.container_high;
    c[ImGuiCol_MenuBarBg] = none;
    // Dialog title bars blend into the dialog: a header row, not a colored strip.
    c[ImGuiCol_TitleBg] = p.surface;
    c[ImGuiCol_TitleBgActive] = p.surface;
    c[ImGuiCol_TitleBgCollapsed] = p.surface;
    c[ImGuiCol_Border] = p.outline_variant;
    c[ImGuiCol_BorderShadow] = none;
    c[ImGuiCol_FrameBg] = p.container;
    c[ImGuiCol_FrameBgHovered] = theme_hover(p.container);
    c[ImGuiCol_FrameBgActive] = theme_pressed(p.container);
    c[ImGuiCol_ScrollbarBg] = none;
    c[ImGuiCol_ScrollbarGrab] = alpha(p.on_surface_variant, dark ? 0.28f : 0.32f);
    c[ImGuiCol_ScrollbarGrabHovered] = alpha(p.on_surface_variant, 0.5f);
    c[ImGuiCol_ScrollbarGrabActive] = alpha(p.on_surface_variant, 0.65f);
    c[ImGuiCol_CheckMark] = p.primary;
    c[ImGuiCol_CheckboxSelectedBg] = p.primary_container;
    c[ImGuiCol_SliderGrab] = p.primary;
    c[ImGuiCol_SliderGrabActive] = theme_mix(p.primary, p.on_surface, 0.2f);
    // Tonal buttons (Material "filled tonal"): visible without outlines.
    c[ImGuiCol_Button] = theme_mix(p.container, p.on_surface, dark ? 0.06f : 0.035f);
    c[ImGuiCol_ButtonHovered] = theme_mix(p.container, p.on_surface, dark ? 0.13f : 0.09f);
    c[ImGuiCol_ButtonActive] = theme_mix(p.container, p.on_surface, dark ? 0.19f : 0.14f);
    c[ImGuiCol_Header] = p.primary_container;
    // No hover boxes: hovered / pressed rows, menu items and tabs light up instead (theme_hot).
    c[ImGuiCol_HeaderHovered] = theme_hot();
    c[ImGuiCol_HeaderActive] = theme_hot();
    c[ImGuiCol_Separator] = p.outline_variant;
    c[ImGuiCol_SeparatorHovered] = p.primary;
    c[ImGuiCol_SeparatorActive] = p.primary;
    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = alpha(p.primary, 0.5f);
    c[ImGuiCol_ResizeGripActive] = p.primary;
    c[ImGuiCol_InputTextCursor] = p.primary;
    // Pill tabs: transparent strip, the selected tab a tonal pill.
    c[ImGuiCol_Tab] = none;
    c[ImGuiCol_TabHovered] = theme_hot();
    c[ImGuiCol_TabSelected] = p.container;
    c[ImGuiCol_TabSelectedOverline] = none;
    c[ImGuiCol_TabDimmed] = none;
    c[ImGuiCol_TabDimmedSelected] = p.container;
    c[ImGuiCol_TabDimmedSelectedOverline] = none;
    c[ImGuiCol_DockingPreview] = alpha(p.primary, 0.4f);
    c[ImGuiCol_DockingEmptyBg] = p.page;
    c[ImGuiCol_PlotLines] = p.primary;
    c[ImGuiCol_PlotLinesHovered] = p.error;
    c[ImGuiCol_PlotHistogram] = p.primary;
    c[ImGuiCol_PlotHistogramHovered] = p.primary;
    c[ImGuiCol_TableHeaderBg] = p.container;
    c[ImGuiCol_TableBorderStrong] = p.outline_variant;
    c[ImGuiCol_TableBorderLight] = p.outline_variant;
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = alpha(t, 0.025f);
    c[ImGuiCol_TextSelectedBg] = alpha(p.primary, dark ? 0.32f : 0.25f);
    c[ImGuiCol_TextLink] = p.primary;
    c[ImGuiCol_NavCursor] = p.primary;
    c[ImGuiCol_ModalWindowDimBg] = p.scrim;
}
void theme_help(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ui_begin_tooltip();         // padded, wrapped
    ImGui::TextUnformatted(text);
    ui_end_tooltip();
}

// Dev: ADE_THEME=light|dark|system picks the theme at start-up (scripted screenshots of both themes).
APP_HOOK(theme_env_init, HOOK_INIT) {
    char v[16];
    const DWORD n = GetEnvironmentVariableA("ADE_THEME", v, sizeof(v));
    if (n > 0 && n < sizeof(v)) theme_set(v);
}
