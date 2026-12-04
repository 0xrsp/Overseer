// Composer slash commands, pure part (app/session_ui_slash.h).
#include "app/session_ui_slash.h"
#include <string.h>

static const SlashInfo s_cmds[SLASH_COUNT] = {
    { "", "", "" },
    { "compact", "[focus]", "Summarize the conversation so far and continue from the summary" },
    { "clear", "", "Start a new session in this project" },
    { "model", "<id>", "Switch the model for this session" },
    { "effort", "<level>", "Reasoning effort: default, none, minimal, low, medium, high, xhigh, max" },
    { "mode", "<plan|ask|auto-edit|full>", "Permission mode for this session" },
    { "retry", "", "Run the failed turn again" },
    { "rewind", "", "Pick a message to rewind the session to" },
};

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

const SlashInfo* slash_info(u8 cmd) { return cmd > SLASH_NONE && cmd < SLASH_COUNT ? &s_cmds[cmd] : nullptr; }

u8 slash_parse(const char* text, char* arg, u32 cap) {
    if (cap) arg[0] = 0;
    if (!text) return SLASH_NONE;
    while (is_space(*text)) ++text;
    if (*text != '/') return SLASH_NONE;
    const char* name = ++text;
    while (*text && !is_space(*text)) ++text;
    const u32 n = (u32)(text - name);
    u8 cmd = SLASH_NONE;
    for (u8 c = SLASH_NONE + 1; c < SLASH_COUNT && !cmd; ++c) {
        const char* k = s_cmds[c].name;
        if (strlen(k) != n) continue;
        u32 i = 0;
        while (i < n && lower(name[i]) == k[i]) ++i;
        if (i == n) cmd = c;
    }
    if (!cmd || !cap) return cmd;
    while (is_space(*text)) ++text;
    const char* end = text + strlen(text);
    while (end > text && is_space(end[-1])) --end;
    u32 len = (u32)(end - text);
    if (len >= cap) {
        len = cap - 1;
        while (len > 0 && ((u8)text[len] & 0xC0) == 0x80) --len;     // whole UTF-8 sequences only
    }
    memcpy(arg, text, len);
    arg[len] = 0;
    return cmd;
}

u32 slash_matches(const char* text, u8* out, u32 cap) {
    if (!text || text[0] != '/') return 0;
    const char* typed = text + 1;
    for (const char* p = typed; *p; ++p)
        if (is_space(*p)) return 0;
    const u32 n = (u32)strlen(typed);
    u32 count = 0;
    for (u8 c = SLASH_NONE + 1; c < SLASH_COUNT && count < cap; ++c) {
        const char* k = s_cmds[c].name;
        if (strlen(k) < n) continue;
        u32 i = 0;
        while (i < n && lower(typed[i]) == k[i]) ++i;
        if (i == n) out[count++] = c;
    }
    return count;
}
