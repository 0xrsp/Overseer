// Command palette matching (text/palette_match.h).
#include "text/palette_match.h"
#include <string.h>

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

bool is_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (u8)c >= 0x80; }

// A word starts at i: the first byte, after a non-word byte, or a lower → upper case step ("McpServer").
bool word_start(const char* s, u32 i) {
    if (i == 0) return true;
    if (!is_word(s[i - 1])) return true;
    return s[i - 1] >= 'a' && s[i - 1] <= 'z' && s[i] >= 'A' && s[i] <= 'Z';
}

bool eq_at(const char* s, u32 i, const char* t, u32 n) {
    for (u32 k = 0; k < n; ++k)
        if (lower(s[i + k]) != lower(t[k])) return false;
    return true;
}

// Best substring hit of t in s: 0 = none, 1 = inside a word, 2 = at a word start, 3 = at the start. *at = its offset.
u8 find_best(const char* s, u32 slen, const char* t, u32 n, u32* at) {
    u8 best = 0;
    for (u32 i = 0; i + n <= slen && best < 3; ++i) {
        if (!eq_at(s, i, t, n)) continue;
        const u8 q = i == 0 ? 3 : word_start(s, i) ? 2 : 1;
        if (q > best) {
            best = q;
            *at = i;
        }
    }
    return best;
}

// t as a subsequence of s, taking word starts first where one still lets the rest match. Fills pos[0..n) and returns
// how many of them are word starts, or -1 when t isn't a subsequence.
i32 subsequence(const char* s, u32 slen, const char* t, u32 n, u32* pos) {
    u32 i = 0;
    i32 starts = 0;
    for (u32 k = 0; k < n; ++k) {
        const char c = lower(t[k]);
        u32 any = slen, ws = slen;
        for (u32 j = i; j < slen; ++j) {
            if (lower(s[j]) != c) continue;
            if (any == slen) any = j;
            if (word_start(s, j)) {
                ws = j;
                break;
            }
        }
        if (any == slen) return -1;
        u32 pick = any;
        if (ws < slen && ws != any) {
            // Jumping to the word start must leave the rest of t matchable after it.
            u32 m = ws + 1, r = k + 1;
            while (r < n && m < slen) {
                if (lower(s[m]) == lower(t[r])) ++r;
                ++m;
            }
            if (r == n) pick = ws;
        }
        if (word_start(s, pick)) ++starts;
        pos[k] = pick;
        i = pick + 1;
    }
    return starts;
}

void mark(u8* hl, u32 from, u32 n) {
    if (!hl) return;
    for (u32 k = from; k < from + n && k < PAL_HL_MAX; ++k) hl[k] = 1;
}

}  // namespace

i32 pal_score(const char* label, const char* extra, const char* query, u8* hl) {
    if (hl) memset(hl, 0, PAL_HL_MAX);
    if (!label) label = "";
    if (!extra) extra = "";
    if (!query) return 0;
    const u32 llen = (u32)strlen(label), elen = (u32)strlen(extra);
    i32 score = 0;
    u32 words = 0;
    const char* p = query;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        const char* t = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        u32 n = (u32)(p - t);
        if (n > PAL_TOKEN_MAX) n = PAL_TOKEN_MAX;
        ++words;
        u32 at = 0;
        const u8 q = find_best(label, llen, t, n, &at);
        if (q) {
            static const i32 BY_QUALITY[4] = { 0, 40, 80, 100 };
            score += BY_QUALITY[q] + (i32)n * 2;
            mark(hl, at, n);
            continue;
        }
        const u8 eq = find_best(extra, elen, t, n, &at);
        if (eq) {
            score += eq >= 2 ? 30 : 15;
            continue;
        }
        if (n < 2) return -1;
        u32 pos[PAL_TOKEN_MAX];
        const i32 starts = subsequence(label, llen, t, n, pos);
        if (starts < 0) return -1;
        // Initials ("sac") score close to a word-start hit; scattered letters barely count.
        score += starts == (i32)n ? 60 : 5 + starts * 4;
        for (u32 k = 0; k < n; ++k) mark(hl, pos[k], 1);
    }
    if (!words) return 0;
    // The whole query at the start of the label ("zoom in" → "Zoom in"), an exact label, shorter labels.
    u32 qlen = (u32)strlen(query);
    while (qlen && (query[qlen - 1] == ' ' || query[qlen - 1] == '\t')) --qlen;
    const char* q0 = query;
    while (*q0 == ' ' || *q0 == '\t') { ++q0; --qlen; }
    if (qlen <= llen && eq_at(label, 0, q0, qlen)) score += qlen == llen ? 80 : 50;
    score += llen < 64 ? (i32)(64 - llen) / 8 : 0;
    return score;
}
