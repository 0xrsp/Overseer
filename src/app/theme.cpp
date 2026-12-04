// UI theme: Follow Windows / Light / Dark, trimmed from peregrine-decomp's theme.cpp (neutral grays, one blue
// accent, 1 px outlines, small radii) + the fonts (Inter embedded, Cascadia Mono / Consolas with merged fallbacks).
#include "app/theme.h"
#include "app/panel.h"
#include "app/app.h"
#include <windows.h>
#include <math.h>
#include <string.h>

ThemeFonts g_fonts;
Palette g_pal;

static f32 s_scale = 1.0f;

static constexpr ImVec4 rgb(u32 hex, f32 a = 1.0f) {
    return ImVec4(((hex >> 16) & 0xFF) / 255.0f, ((hex >> 8) & 0xFF) / 255.0f, (hex & 0xFF) / 255.0f, a);
}

ImVec4 theme_mix(ImVec4 a, ImVec4 b, f32 t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

static ImVec4 alpha(ImVec4 c, f32 a) { return ImVec4(c.x, c.y, c.z, a); }

// ---- theme table ---------------------------------------------------------------------------------------
// Colors as 0xRRGGBB (peregrine's Light / Dark rows):
//   page    window background (tab strip)   line     separators
//   card    selected tab, panels            border   control outlines
//   raised  input frames, popups            text / dim  body and secondary text
//   primary accent; ok / warn / error
namespace {
struct ThemeDef {
    const char* name;
    const char* id;
    bool dark;
    u32 page, card, raised, line, border, text, dim, primary, ok, warn, error;
};
}  // namespace

static const ThemeDef THEMES[] = {
    { "Light", "light", false, 0xF3F3F3, 0xFFFFFF, 0xF7F7F7, 0xE0E0E0, 0x8A8A8A, 0x1F1F1F, 0x5E5E5E, 0x005FB8, 0x0F7B0F, 0x9D5D00, 0xC42B1C },
    { "Dark", "dark", true, 0x181818, 0x1F1F1F, 0x272727, 0x333333, 0x6E6E6E, 0xE6E6E6, 0xA3A3A3, 0x4CA2F5, 0x6CCB5F, 0xE5B33E, 0xFF6B6B },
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
    p.container = rgb(d->raised);
    p.on_surface = rgb(d->text);
    p.on_surface_variant = rgb(d->dim);
    p.outline = rgb(d->border);
    p.outline_variant = rgb(d->line);
    p.primary = rgb(d->primary);
    p.on_primary = contrast(p.surface, p.primary) >= contrast(p.on_surface, p.primary) ? p.surface : p.on_surface;
    p.primary_container = theme_mix(p.surface, p.primary, d->dark ? 0.22f : 0.14f);
    p.ok = rgb(d->ok);
    p.warn = rgb(d->warn);
    p.error = rgb(d->error);
    p.code_bg = d->dark ? theme_mix(p.page, p.on_surface, 0.035f) : theme_mix(p.surface, p.on_surface, 0.045f);
    p.bubble = theme_mix(p.surface, p.primary, d->dark ? 0.16f : 0.09f);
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

// ---- fonts ---------------------------------------------------------------------------------------------

// Sharp text: rasterize at the exact pixel size, no oversampling, glyph advances snapped to pixels. The font data
// is never owned by the atlas: it is the embedded resource or a read-only mapping of the font file.
static ImFontConfig sharp_config(bool merge) {
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;
    cfg.OversampleH = 1;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = true;
    cfg.MergeMode = merge;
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
// and fallback glyphs are baked lazily). Shared by the UI and mono fonts.
static MappedFont s_files[] = {
    { L"CascadiaMono.ttf" }, { L"consola.ttf" }, { L"segoeui.ttf" }, { L"seguisb.ttf" }, { L"seguisym.ttf" }, { L"seguiemj.ttf" },
    { L"msgothic.ttc" }, { L"msyh.ttc" }, { L"malgun.ttf" },
};

// Fallbacks merged after the main font, in lookup order: symbols / box drawing, Japanese (kana + common kanji),
// Chinese (wider Han coverage), Korean (Hangul), emoji (monochrome outlines). Missing files are skipped. Only the
// glyphs actually used are baked, and the files are mapped, so the cost is address space plus the touched pages.
static const wchar_t* const FALLBACKS[] = { L"seguisym.ttf", L"msgothic.ttc", L"msyh.ttc", L"malgun.ttf", L"seguiemj.ttf" };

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

static ImFont* add_file_font(const wchar_t* file, bool merge) {
    MappedFont* m = map_font(file);
    if (!m) return nullptr;
    ImFontConfig cfg = sharp_config(merge);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(m->data, (int)m->size, 0.0f, &cfg);
}

static void add_fallbacks() {
    for (const wchar_t* f : FALLBACKS) add_file_font(f, true);
}

static ImFont* add_embedded_font(const wchar_t* name) {
    HMODULE m = (HMODULE)app_module();      // ade.dll (src/app/gui.rc)
    HRSRC res = FindResourceW(m, name, MAKEINTRESOURCEW(10));    // 10 = RT_RCDATA
    if (!res) return nullptr;
    HGLOBAL h = LoadResource(m, res);
    const DWORD size = SizeofResource(m, res);
    void* data = h ? LockResource(h) : nullptr;
    if (!data || !size) return nullptr;
    ImFontConfig cfg = sharp_config(false);
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(data, (int)size, 0.0f, &cfg);
}

void theme_load_fonts() {
    // UI: Inter (embedded) → Segoe UI, + the fallbacks (⚙ ▾, CJK tab titles, ...).
    g_fonts.regular = add_embedded_font(L"ADE_FONT_INTER");
    if (!g_fonts.regular) g_fonts.regular = add_file_font(L"segoeui.ttf", false);
    if (g_fonts.regular) add_fallbacks();
    // Emphasis (markdown bold, headings): Inter Medium -> Segoe UI Semibold, same fallbacks.
    g_fonts.bold = add_embedded_font(L"ADE_FONT_INTER_MEDIUM");
    if (!g_fonts.bold) g_fonts.bold = add_file_font(L"seguisb.ttf", false);
    if (g_fonts.bold) add_fallbacks();
    // Terminal: Cascadia Mono → Consolas, + the same fallbacks. Merged sources are only consulted for glyphs the
    // mono font lacks; term_view places every glyph on the cell grid, so their metrics don't matter.
    g_fonts.mono = add_file_font(L"CascadiaMono.ttf", false);
    if (!g_fonts.mono) g_fonts.mono = add_file_font(L"consola.ttf", false);
    if (g_fonts.mono) add_fallbacks();
    if (!g_fonts.regular) g_fonts.regular = ImGui::GetIO().Fonts->AddFontDefault();
    if (!g_fonts.mono) g_fonts.mono = g_fonts.regular;
    if (!g_fonts.bold) g_fonts.bold = g_fonts.regular;
}

// ---- style ---------------------------------------------------------------------------------------------

void theme_apply_style(f32 scale) {
    s_scale = scale;
    g_pal = make_palette(&THEMES[s_cur]);
    const Palette& p = g_pal;

    ImGuiStyle& s = ImGui::GetStyle();
    const f32 font_scale_main = s.FontScaleMain;
    s = ImGuiStyle();
    s.WindowPadding = ImVec2(10, 8);
    s.FramePadding = ImVec2(7, 4);
    s.ItemSpacing = ImVec2(8, 5);
    s.ItemInnerSpacing = ImVec2(6, 4);
    s.CellPadding = ImVec2(6, 2);
    s.IndentSpacing = 14;
    s.ScrollbarSize = 10;
    s.ScrollbarPadding = 1;
    s.GrabMinSize = 12;
    s.TabBarOverlineSize = 2;
    s.TabBarBorderSize = 1;
    s.TabMinWidthShrink = 80;
    s.WindowRounding = 4;
    s.ChildRounding = 3;
    s.FrameRounding = 3;
    s.PopupRounding = 4;
    s.ScrollbarRounding = 4;
    s.GrabRounding = 2;
    s.TabRounding = 3;
    s.WindowBorderSize = 1;
    s.ChildBorderSize = 1;
    s.PopupBorderSize = 1;
    s.FrameBorderSize = 1;
    s.TabBorderSize = 0;
    s.TabCloseButtonMinWidthSelected = -1.0f;       // × always on the selected tab, on the others while hovered
    s.TabCloseButtonMinWidthUnselected = 0.0f;
    s.SeparatorTextBorderSize = 1;
    s.DisabledAlpha = 0.45f;
    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
    s.FontScaleMain = font_scale_main;
    s.FontSizeBase = roundf(15.0f * scale) / scale;    // whole-pixel body text (15 px at 100 %)

    ImVec4* c = s.Colors;
    const ImVec4 none = { 0, 0, 0, 0 };
    const ImVec4 t = p.on_surface;
    const bool dark = theme_is_dark();
    c[ImGuiCol_Text] = p.on_surface;
    c[ImGuiCol_TextDisabled] = p.on_surface_variant;
    c[ImGuiCol_WindowBg] = p.surface;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_PopupBg] = dark ? p.container : p.surface;
    c[ImGuiCol_MenuBarBg] = p.page;
    c[ImGuiCol_TitleBg] = p.page;
    c[ImGuiCol_TitleBgActive] = theme_mix(p.page, p.on_surface, 0.05f);
    c[ImGuiCol_TitleBgCollapsed] = p.page;
    c[ImGuiCol_Border] = theme_mix(p.outline_variant, p.outline, 0.4f);
    c[ImGuiCol_BorderShadow] = none;
    c[ImGuiCol_FrameBg] = p.container;
    c[ImGuiCol_FrameBgHovered] = theme_mix(p.container, p.on_surface, 0.06f);
    c[ImGuiCol_FrameBgActive] = theme_mix(p.container, p.on_surface, 0.12f);
    c[ImGuiCol_ScrollbarBg] = none;
    c[ImGuiCol_ScrollbarGrab] = alpha(p.outline, 0.45f);
    c[ImGuiCol_ScrollbarGrabHovered] = alpha(p.outline, 0.7f);
    c[ImGuiCol_ScrollbarGrabActive] = p.outline;
    c[ImGuiCol_CheckMark] = p.primary;
    c[ImGuiCol_SliderGrab] = p.primary;
    c[ImGuiCol_SliderGrabActive] = theme_mix(p.primary, p.on_surface, 0.25f);
    c[ImGuiCol_Button] = none;                          // outlined (frame border)
    c[ImGuiCol_ButtonHovered] = alpha(t, 0.08f);
    c[ImGuiCol_ButtonActive] = alpha(t, 0.14f);
    c[ImGuiCol_Header] = p.primary_container;
    c[ImGuiCol_HeaderHovered] = theme_mix(dark ? p.container : p.surface, p.on_surface, 0.08f);
    c[ImGuiCol_HeaderActive] = theme_mix(p.primary_container, p.on_surface, 0.08f);
    c[ImGuiCol_Separator] = p.outline_variant;
    c[ImGuiCol_SeparatorHovered] = p.primary;
    c[ImGuiCol_SeparatorActive] = p.primary;
    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = alpha(p.primary, 0.5f);
    c[ImGuiCol_ResizeGripActive] = p.primary;
    c[ImGuiCol_InputTextCursor] = p.on_surface;
    // Tab strip: one flat page-colored strip; the selected tab takes the surface color with the accent overline.
    c[ImGuiCol_Tab] = p.page;
    c[ImGuiCol_TabHovered] = theme_mix(p.page, p.on_surface, 0.07f);
    c[ImGuiCol_TabSelected] = p.surface;
    c[ImGuiCol_TabSelectedOverline] = p.primary;
    c[ImGuiCol_TabDimmed] = p.page;
    c[ImGuiCol_TabDimmedSelected] = p.surface;
    c[ImGuiCol_TabDimmedSelectedOverline] = theme_mix(p.surface, p.primary, 0.5f);
    c[ImGuiCol_DockingPreview] = alpha(p.primary, 0.4f);
    c[ImGuiCol_DockingEmptyBg] = p.page;
    c[ImGuiCol_PlotLines] = p.primary;
    c[ImGuiCol_PlotLinesHovered] = p.error;
    c[ImGuiCol_PlotHistogram] = p.primary;
    c[ImGuiCol_PlotHistogramHovered] = p.primary;
    c[ImGuiCol_TableHeaderBg] = theme_mix(p.surface, p.on_surface, 0.04f);
    c[ImGuiCol_TableBorderStrong] = p.outline_variant;
    c[ImGuiCol_TableBorderLight] = p.outline_variant;
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = alpha(t, 0.03f);
    c[ImGuiCol_TextSelectedBg] = alpha(p.primary, 0.30f);
    c[ImGuiCol_TextLink] = p.primary;
    c[ImGuiCol_NavCursor] = p.primary;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, dark ? 0.45f : 0.25f);
}

void theme_help(const char* text) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// Dev: ADE_THEME=light|dark|system picks the theme at start-up (scripted screenshots of both themes).
APP_HOOK(theme_env_init, HOOK_INIT) {
    char v[16];
    const DWORD n = GetEnvironmentVariableA("ADE_THEME", v, sizeof(v));
    if (n > 0 && n < sizeof(v)) theme_set(v);
}
