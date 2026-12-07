#pragma once
// Command palette (DESIGN.md §12, decision 76; Ctrl+Shift+P, View → Command palette…): one search box over
// everything the app can do or show — menu commands, panels, themes, every setting, chats, projects and accounts —
// picking a row runs it or jumps to it. Matching is text/palette_match.h.
//
// Two self-registering sources, so new features never edit a central list:
//
//     COMMAND(cmd_zoom_in, "View", "Zoom in", "Ctrl+=", "bigger larger scale") { zoom_step(1); }
//     ...in the menu hook:  MENU_COMMAND(cmd_zoom_in);       // the menu item comes from the same row
//
//     PALETTE_SOURCE(chats_palette) { for (...) { PaletteItem* it = palette_add(out, PAL_CHAT, title, run); ... } }
//
// Commands are static rows (the menus draw them with MENU_COMMAND, so label and shortcut can't drift). Sources run
// each time the palette opens and add the items that depend on state (sessions, accounts, settings rows).
#include "zc/types.h"

// ---- commands ----------------------------------------------------------------------------------------------

struct CommandReg {
    const char* menu;           // "File", "View", "Help": its group in the palette
    const char* label;          // as in the menu, "…" included
    const char* shortcut;       // shown beside it, or null
    const char* keywords;       // more words to find it by, or null
    void (*run)();
    bool (*enabled)();          // null = always
    CommandReg* next;
};
void command_register(CommandReg* c);
CommandReg* command_first();
struct CommandAutoReg { CommandAutoReg(CommandReg* c) { command_register(c); } };

#define COMMAND_IF(fn_name, menu, label, shortcut, keywords, enabled_fn)                \
    static void fn_name();                                                              \
    static CommandReg fn_name##_cmd = { menu, label, shortcut, keywords, fn_name, enabled_fn, nullptr }; \
    static CommandAutoReg fn_name##_cmd_auto(&fn_name##_cmd);                           \
    static void fn_name()
#define COMMAND(fn_name, menu, label, shortcut, keywords) COMMAND_IF(fn_name, menu, label, shortcut, keywords, nullptr)

// ImGui::MenuItem for a command row (inside BeginMenu); runs it when picked. `label` overrides the row's (dynamic
// text such as "Reset zoom (120 %)"), `checked` draws a check mark.
bool menu_command(const CommandReg* c, const char* label = nullptr, bool checked = false);
#define MENU_COMMAND(fn_name) menu_command(&fn_name##_cmd)

// ---- items from sources ------------------------------------------------------------------------------------

// Kinds, in the order an empty query lists them.
enum PaletteKind : u8 { PAL_COMMAND, PAL_VIEW, PAL_SETTING, PAL_CHAT, PAL_PROJECT, PAL_ACCOUNT, PAL_KIND_COUNT };

struct PaletteItem;
using PaletteRun = void (*)(const PaletteItem* it);
struct PaletteItem {
    char label[160];            // the row's text, searched and highlighted
    char detail[96];            // dim text on the right, searched: "View", "Settings › General", a project name
    char shortcut[32];
    const char* keywords;       // static string, searched but not shown; may be null
    const char* icon;           // app/icons.h glyph; null = the kind's icon
    u8 kind;                    // PaletteKind
    bool disabled;              // listed dim, can't be picked
    PaletteRun run;
    const void* p;              // arguments for run (p: static data only, e.g. a CommandReg)
    u32 n;
    char a[32];
    char b[64];
};
struct PaletteSink;
// Adds an item (label cut to fit); null when the list is full. Fill detail / args on the returned row.
PaletteItem* palette_add(PaletteSink* out, u8 kind, const char* label, PaletteRun run);

struct PaletteSourceReg {
    const char* name;
    void (*fn)(PaletteSink* out);
    PaletteSourceReg* next;
};
void palette_source_register(PaletteSourceReg* r);
struct PaletteSourceAutoReg { PaletteSourceAutoReg(PaletteSourceReg* r) { palette_source_register(r); } };
#define PALETTE_SOURCE(fn_name)                                                         \
    static void fn_name(PaletteSink* out);                                              \
    static PaletteSourceReg fn_name##_src = { #fn_name, fn_name, nullptr };             \
    static PaletteSourceAutoReg fn_name##_src_auto(&fn_name##_src);                     \
    static void fn_name(PaletteSink* out)

// Settings rows (one table per Settings page, settings_ui_<page>.cpp): picking one opens the page, scrolls to the
// row and flashes it (ui_jump_arm).
struct PaletteSetting {
    const char* section;        // the page's section header, or null
    const char* label;          // shown in the palette
    const char* keywords;       // or null
    const char* row = nullptr;  // the row's own label text (ui_row_label / ui_checkbox / ui_separator_text); null = label
};
void palette_add_settings(PaletteSink* out, u8 page, const PaletteSetting* rows, u32 count);

// ---- the window ----------------------------------------------------------------------------------------------

void palette_open();
void palette_toggle();
bool palette_is_open();
