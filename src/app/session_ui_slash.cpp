// Composer slash commands, pure part (app/session_ui_slash.h).
#include "app/session_ui_slash.h"
#include <string.h>

static const SlashInfo s_cmds[SLASH_COUNT] = {
    { "", "", "" },
    { "compact", "[focus]", "Summarize the conversation so far and continue from the summary" },
    { "clear", "", "Start a new session in this project" },
    { "account", "<name>", "Switch this session to another account" },
    { "model", "<id>", "Switch the model for this session" },
    { "effort", "<level>", "Reasoning effort: none, minimal, low, medium, high, xhigh, max" },
    { "mode", "<plan|ask|auto-edit|full>", "Permission mode for this session" },
    { "retry", "", "Run the failed turn again" },
    { "rewind", "", "Pick a message to rewind the session to" },
    { "watch", "<pull request>", "Watch a pull request's CI (URL, owner/repo#12 or 12): the agent hears when it finishes" },
    { "fix", "<pull request>", "Alias for /watch: watch a pull request's CI (URL, owner/repo#12 or 12)" },
    { "review", "<pull request> [focus]", "Review a pull request, fix all findings and watch its CI (URL, owner/repo#12 or 12)" },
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

bool slash_arg_typing(const char* text, u8* cmd, const char** partial) {
    if (!text || text[0] != '/') return false;
    const char* p = text + 1;
    while (*p && !is_space(*p)) ++p;
    if (*p != ' ' && *p != '\t') return false;
    const u8 c = slash_parse(text, nullptr, 0);
    if (!c || !s_cmds[c].args[0]) return false;
    while (*p == ' ' || *p == '\t') ++p;
    for (const char* q = p; *q; ++q)
        if (*q == '\n' || *q == '\r') return false;
    *cmd = c;
    *partial = p;
    return true;
}

// Length of `typed` without trailing white space.
static u32 trimmed_len(const char* typed) {
    u32 n = (u32)strlen(typed);
    while (n && is_space(typed[n - 1])) --n;
    return n;
}

static bool is_word_char(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || ((u8)c & 0x80); }

static bool iprefix(const char* s, const char* typed, u32 n) {
    for (u32 i = 0; i < n; ++i)
        if (!s[i] || lower(s[i]) != lower(typed[i])) return false;
    return true;
}

static u32 score_one(const char* s, const char* typed, u32 n) {
    if (!s[0]) return 0;
    if (iprefix(s, typed, n)) return s[n] ? 2 : 3;
    for (const char* p = s + 1; *p; ++p)
        if (is_word_char(*p) && !is_word_char(p[-1]) && iprefix(p, typed, n)) return 1;
    return 0;
}

u32 slash_arg_score(const char* typed, const SlashArg* a) {
    const u32 n = trimmed_len(typed);
    if (!n) return 2;
    const u32 v = score_one(a->value, typed, n), l = score_one(a->label, typed, n);
    return v > l ? v : l;
}

u32 slash_arg_filter(const char* typed, const SlashArg* args, u32 n, u32* order) {
    u32 count = 0;
    for (u32 want = 3; want >= 1; --want)
        for (u32 i = 0; i < n; ++i)
            if (slash_arg_score(typed, &args[i]) == want) order[count++] = i;
    return count;
}

i32 slash_arg_pick(const char* typed, const SlashArg* args, u32 n, u32* fits) {
    i32 best = -1;
    u32 best_score = 0, at_best = 0, count = 0;
    for (u32 i = 0; i < n; ++i) {
        const u32 sc = slash_arg_score(typed, &args[i]);
        if (!sc) continue;
        ++count;
        if (sc > best_score) {
            best_score = sc;
            best = (i32)i;
            at_best = 0;
        }
        if (sc == best_score) ++at_best;
    }
    if (fits) *fits = count;
    return trimmed_len(typed) && at_best == 1 ? best : -1;
}
