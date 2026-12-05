#pragma once
// Composer slash commands (DESIGN §12), the pure part: the command table, parsing on send and the autocomplete
// matches (command names, then argument values). Text that starts with '/' but isn't a known command is sent as a
// normal message. Running a command and listing its argument values is session_ui_cmds.cpp. The tests compile this
// file directly (the GUI isn't linked into them).
#include "zc/types.h"

enum SlashCmd : u8 {
    SLASH_NONE,
    SLASH_COMPACT,          // /compact [focus]
    SLASH_CLEAR,            // /clear: new session in the same project
    SLASH_ACCOUNT,          // /account <name>
    SLASH_MODEL,            // /model <id or name>
    SLASH_EFFORT,           // /effort <level>
    SLASH_MODE,             // /mode <plan|ask|auto-edit|full>
    SLASH_RETRY,            // /retry
    SLASH_REWIND,           // /rewind: opens the rewind picker
    SLASH_WATCH,            // /watch [pr] <pull request URL | owner/repo#N | N>: watch its CI (agent/prwatch.h)
    SLASH_FIX,              // /fix [pr] <pull request URL | owner/repo#N | N>: alias for /watch
    SLASH_REVIEW,           // /review [pr] <pull request URL | owner/repo#N | N> [focus]: review PR, fix findings, watch CI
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

// One value a command's argument can take (the argument popup, picking on send).
struct SlashArg {
    char value[96];         // what goes after "/name " ("claude-opus-5-5", "high", "Work Max")
    char label[96];         // what the popup shows ("Opus 5.5", "High", "Work Max · Claude Code")
    char hint[64];          // dim text after the label ("" = none)
    bool current;           // the session's current setting
};
// While `text` is a known command that takes arguments + white space + a partial argument on one line: the command
// and the partial argument (leading white space skipped). False otherwise.
bool slash_arg_typing(const char* text, u8* cmd, const char** partial);
// How well `typed` fits an argument value (ASCII case-insensitive): 3 equal to the value or label, 2 a prefix of
// either, 1 a prefix of a word inside either ("opus" fits "Claude Opus 5.5"), 0 no match. Empty `typed` fits all (2).
u32 slash_arg_score(const char* typed, const SlashArg* a);
// Fills `order` with the indexes of the args `typed` fits, best first (table order among equals). Returns the count.
u32 slash_arg_filter(const char* typed, const SlashArg* args, u32 n, u32* order);
// The arg `typed` means: the only one with the best score ("h" → high over "Extra high"). -1 when none or
// ambiguous (`fits` gets the number of args it fits either way).
i32 slash_arg_pick(const char* typed, const SlashArg* args, u32 n, u32* fits);
