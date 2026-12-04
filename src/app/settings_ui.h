#pragma once
// Settings window internals + extras. The opener settings_ui_open() is in app/windows.h.
#include "core/types.h"

enum SettingsPage : u8 { SET_GENERAL, SET_MODELS, SET_INSTRUCTIONS, SET_PERMISSIONS, SET_MCP, SET_ABOUT, SET_PAGE_COUNT };

void settings_ui_open_page(u8 page);
bool settings_ui_is_open();

// Preamble override (preamble.md in the config folder): the text when the user replaced the built-in app preamble,
// null otherwise. For TurnContext.preamble_override. UI thread.
const char* settings_preamble_override();

// Pages (settings_ui_<page>.cpp). Each edits g_config and calls state_config_changed().
void settings_draw_general();
void settings_draw_models();                // default model + effort per provider / harness
void settings_draw_instructions();
bool settings_instructions_dirty();         // unsaved instructions.md / preamble edits (nav marker)
void settings_draw_permissions();
void settings_draw_mcp();
void settings_draw_about();
void settings_pages_reset();                // window (re)opened: re-detect, reload files that aren't dirty
void settings_reset_general();
void settings_reset_instructions();
f32 settings_label_w();
