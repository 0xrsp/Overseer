#pragma once
// Composer slash commands (DESIGN §12), the pure part: the command table, parsing on send and the autocomplete
// matches. Text that starts with '/' but isn't a known command is sent as a normal message. Running a command is
// sessui_slash (session_ui.h). The tests compile this file directly (the GUI isn't linked into them).
#include "core/types.h"

enum SlashCmd : u8 {
    SLASH_NONE,
    SLASH_COMPACT,          // /compact [focus]
    SLASH_CLEAR,            // /clear: new session in the same project
    SLASH_MODEL,            // /model <id or name>
    SLASH_EFFORT,           // /effort <level>
    SLASH_MODE,             // /mode <plan|ask|auto-edit|full>
    SLASH_RETRY,            // /retry
    SLASH_REWIND,           // /rewind: opens the rewind picker
    SLASH_COUNT
};

struct SlashInfo {
    const char* name;       // "compact" (without the '/')
    const char* args;       // "[focus]", "<id>", "" (for the popup)
    const char* help;
};
const SlashInfo* slash_info(u8 cmd);    // null for SLASH_NONE / unknown

// "/name args": leading / trailing white space ignored, the name is ASCII case-insensitive and ends at white space;
// `arg` gets the trimmed rest (cut to cap). Commands without arguments ignore any. SLASH_NONE when `text` isn't a
// known command.
u8 slash_parse(const char* text, char* arg, u32 cap);
// Autocomplete: while `text` is '/' + a partial name (no white space yet), the commands whose name starts with it,
// in table order. Returns the count (0 = no popup).
u32 slash_matches(const char* text, u8* out, u32 cap);
