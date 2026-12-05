// Suggested replies (suggest.h): the trailing <suggested-replies> block of an agent message.
#include "text/suggest.h"
#include "zc/json.h"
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

// Generic "do nothing" replies that only waste a turn if clicked (matched after ASCII lowercase, '-' / ',' -> ' ',
// space collapse, and stripping trailing punctuation). Bare "No" / "Looks good" / "Keep <thing>" stay allowed because
// they can answer a blocking question or approve a plan.
const char* const NOOP_REPLIES[] = {
    "do nothing",
    "nothing",
    "nothing else",
    "nothing for now",
    "nothing more",
    "no action",
    "no action needed",
    "no changes",
    "no changes needed",
    "no further changes",
    "no thanks",
    "no thank you",
    "not now",
    "not yet",
    "not right now",
    "maybe later",
    "later",
    "never mind",
    "nevermind",
    "keep for now",
    "keep it for now",
    "keep them for now",
    "keep as is",
    "keep it as is",
    "keep them as is",
    "keep it now",
    "keep them now",
    "leave for now",
    "leave it",
    "leave them",
    "leave it for now",
    "leave them for now",
    "leave as is",
    "leave it as is",
    "leave them as is",
    "leave it alone",
    "leave them alone",
    "leave it be",
    "leave them be",
    "skip for now",
    "skip it for now",
    "skip this for now",
    "ignore for now",
    "ignore it for now",
    "pass for now",
    "all set",
    "we're done",
    "we are done",
    "that's all",
    "that is all",
    "that's it",
    "that is it",
    "dismiss",
};

bool is_noop(const char* s) {
    char norm[SUGGEST_LEN];
    u32 n = 0;
    for (const u8* p = (const u8*)s; *p && n + 1 < SUGGEST_LEN;) {
        if (p[0] == 0xE2 && p[1] == 0x80 && p[2] == 0x99) {
            norm[n++] = '\'';
            p += 3;
            continue;
        }
        u8 c = *p++;
        if (c >= 'A' && c <= 'Z') c = (u8)(c + ('a' - 'A'));
        if (c == ' ' || c == ',' || c == '-') {
            if (n && norm[n - 1] != ' ') norm[n++] = ' ';
        } else {
            norm[n++] = (char)c;
        }
    }
    while (n > 0 && (norm[n - 1] == ' ' || norm[n - 1] == '.' || norm[n - 1] == '!' || norm[n - 1] == '?')) --n;
    norm[n] = 0;
    for (const char* x : NOOP_REPLIES)
        if (!strcmp(norm, x)) return true;
    return false;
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
        if (clean_line(text + i, e - i, item, SUGGEST_LEN) && !is_noop(item)) {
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
               "When ending a turn with a question or obvious next step, append 1-4 short user-voiced reply buttons at "
               "the very end (hidden by the app; omit if nothing to offer):\n\n"
               "<suggested-replies>\n"
               "Merge into dev\n"
               "Commit to a new branch\n"
               "</suggested-replies>\n\n"
               "One specific, self-contained reply per line; still state the question or options in your text. "
               "Clicking a button sends a message and runs a new turn, so only include replies that ask you to act or "
               "answer a blocking decision; never add do-nothing options (e.g. \"Keep it for now\", \"Leave it\", "
               "\"Not yet\", \"No thanks\").\n",
               heading);
}
