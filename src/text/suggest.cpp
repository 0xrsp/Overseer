// Suggested replies (suggest.h): the trailing <suggested-replies> block of an agent message.
#include "text/suggest.h"
#include "core/json.h"
#include <string.h>

namespace {

const char OPEN[] = "<suggested-replies>";
const char CLOSE[] = "</suggested-replies>";
constexpr u32 OPEN_LEN = sizeof(OPEN) - 1;
constexpr u32 CLOSE_LEN = sizeof(CLOSE) - 1;

bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool inline_blank(char c) { return c == ' ' || c == '\t'; }

// Start of the line holding `at` when only spaces / tabs precede `at` on it; ~0u otherwise.
u32 line_start_before(const char* s, u32 at) {
    u32 i = at;
    while (i > 0 && inline_blank(s[i - 1])) --i;
    return i == 0 || s[i - 1] == '\n' ? i : ~0u;
}

const char* find(const char* s, u32 from, u32 len, const char* what, u32 wlen) {
    for (u32 i = from; i + wlen <= len; ++i)
        if (s[i] == what[0] && !memcmp(s + i, what, wlen)) return s + i;
    return nullptr;
}

struct Block {
    u32 line;           // start of the line with the opening tag
    u32 body, body_end; // replies between the tags (body_end = len when unclosed)
};

// The last opening tag at a line start; valid when only whitespace follows its closing tag (or it has none).
bool find_block(const char* s, u32 len, Block* b) {
    if (!s || len < OPEN_LEN) return false;
    for (u32 i = len - OPEN_LEN + 1; i-- > 0;) {
        if (s[i] != '<' || memcmp(s + i, OPEN, OPEN_LEN)) continue;
        const u32 line = line_start_before(s, i);
        if (line == ~0u) continue;
        b->line = line;
        b->body = i + OPEN_LEN;
        const char* c = find(s, b->body, len, CLOSE, CLOSE_LEN);
        if (!c) {
            b->body_end = len;
            return true;
        }
        b->body_end = (u32)(c - s);
        for (u32 k = b->body_end + CLOSE_LEN; k < len; ++k)
            if (!blank(s[k])) return false;
        return true;
    }
    return false;
}

u32 trim_end(const char* s, u32 n) {
    while (n > 0 && blank(s[n - 1])) --n;
    return n;
}

// One reply line: bullet / number / quotes dropped. Returns its length in out (0 = skip).
u32 clean_line(const char* s, u32 n, char* out, u32 cap) {
    while (n && inline_blank(*s)) { ++s; --n; }
    n = trim_end(s, n);
    if (n >= 2 && (s[0] == '-' || s[0] == '*' || s[0] == '+') && inline_blank(s[1])) { s += 2; n -= 2; }
    else if (n >= 4 && !memcmp(s, "\xE2\x80\xA2", 3) && inline_blank(s[3])) { s += 4; n -= 4; }   // bullet
    else {
        u32 d = 0;
        while (d < n && d < 3 && s[d] >= '0' && s[d] <= '9') ++d;
        if (d && d + 1 < n && (s[d] == '.' || s[d] == ')') && inline_blank(s[d + 1])) { s += d + 2; n -= d + 2; }
    }
    while (n && inline_blank(*s)) { ++s; --n; }
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') { ++s; n -= 2; }
    else if (n >= 6 && !memcmp(s, "\xE2\x80\x9C", 3) && !memcmp(s + n - 3, "\xE2\x80\x9D", 3)) { s += 3; n -= 6; }
    while (n && inline_blank(*s)) { ++s; --n; }
    n = trim_end(s, n);
    if (!n || n >= cap) return 0;
    for (u32 i = 0; i < n; ++i) out[i] = (u8)s[i] < 0x20 ? ' ' : s[i];
    out[n] = 0;
    return n;
}

}  // namespace

u32 suggest_visible_len(const char* text, u32 len, bool streaming) {
    Block b;
    if (find_block(text, len, &b)) return trim_end(text, b.line);
    if (!streaming || !len) return len;
    // An opening tag still arriving: the last line is a prefix of it.
    u32 start = len;
    while (start > 0 && text[start - 1] != '\n') --start;
    u32 i = start;
    while (i < len && inline_blank(text[i])) ++i;
    const u32 n = len - i;
    if (n && n < OPEN_LEN && !memcmp(text + i, OPEN, n)) return trim_end(text, start);
    return len;
}

bool suggest_parse(const char* text, u32 len, Suggestions* out) {
    out->count = 0;
    Block b;
    if (!find_block(text, len, &b)) return false;
    u32 i = b.body;
    while (i < b.body_end && out->count < SUGGEST_MAX) {
        u32 e = i;
        while (e < b.body_end && text[e] != '\n') ++e;
        char* item = out->items[out->count];
        if (clean_line(text + i, e - i, item, SUGGEST_LEN)) {
            bool dup = false;
            for (u32 k = 0; k < out->count && !dup; ++k) dup = !strcmp(out->items[k], item);
            if (!dup) ++out->count;
        }
        i = e + 1;
    }
    return out->count > 0;
}

void suggest_rule_text(const char* heading, Vec<char>* out) {
    buf_printf(out,
               "%s Suggested replies\n\n"
               "When you end your turn with a question for the user, or with a next step they are likely to want, "
               "finish your last message with a block of 2-4 suggested replies. The app hides the block and shows "
               "each line as a button; a click sends that line as the user's next message. For example:\n\n"
               "<suggested-replies>\n"
               "Merge into dev\n"
               "Commit to a new branch\n"
               "</suggested-replies>\n\n"
               "- One reply per line, written as the user would say it: short (a few words), specific and "
               "self-contained. Yes / no questions get \"Yes\" / \"No\" (or a more specific \"Yes, delete them\"), "
               "a choice gets one line per option, finished work gets its obvious follow-ups: \"Commit to dev\" or "
               "\"Commit to a new branch\" for uncommitted changes, \"Merge into dev\" for a finished branch, \"Fix "
               "it here\" / \"Fix it on a new branch\" for a bug you found.\n"
               "- Still ask the question or name the options in your text: the block only adds the buttons, and the "
               "user may type something else instead.\n"
               "- Put the block at the very end of the last message of your turn, after everything else, at most "
               "once. Leave it out when there is nothing to ask or offer. The buttons appear only once your turn "
               "has ended.\n",
               heading);
}
