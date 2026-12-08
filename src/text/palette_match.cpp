// Command palette matching (text/palette_match.h).
#include "text/palette_match.h"
#include <string.h>

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

bool is_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (u8)c >= 0x80; }

// A word starts at i: the first byte, after a non-word byte, or a lower → upper case step ("McpServer").
bool word_start(const char* s, u32 i) {
    if (i == 0) return true;
    if (!is_word(s[i - 1])) return is_word(s[i]);
    return s[i - 1] >= 'a' && s[i - 1] <= 'z' && s[i] >= 'A' && s[i] <= 'Z';
}

bool eq_at(const char* s, u32 i, const char* t, u32 n) {
    for (u32 k = 0; k < n; ++k)
        if (lower(s[i + k]) != lower(t[k])) return false;
    return true;
}

// Best substring hit of t in s: 0 = none, 1 = inside a word, 2 = at a word start, 3 = at the start. *at = its offset.
// Inside-word hits count only for words of 3+ bytes (one or two letters inside words match nearly everything).
u8 find_best(const char* s, u32 slen, const char* t, u32 n, u32* at, bool inside_ok) {
    u8 best = 0;
    for (u32 i = 0; i + n <= slen && best < 3; ++i) {
        if (!eq_at(s, i, t, n)) continue;
        const u8 q = i == 0 ? 3 : word_start(s, i) ? 2 : 1;
        if (q == 1 && (!inside_ok || n < 3)) continue;
        if (q > best) {
            best = q;
            *at = i;
        }
    }
    return best;
}

// ---- word-prefix chunks ("sac" → Search all chats, "zoin" → Zoom in) ----

// t split into pieces, in order, each the start of a later word of s. Longest pieces are tried first; a step budget
// bounds the backtracking on odd inputs. pos gets the matched byte offsets; returns the number of pieces, 0 = none.
struct Chunks {
    const char* s;
    u32 slen;
    const char* t;
    u32 n;
    u32* pos;
    u32 budget;
};

u32 chunks_from(Chunks* c, u32 ti, u32 from, u32 pieces) {
    if (ti == c->n) return pieces;
    for (u32 w = from; w < c->slen; ++w) {
        if (!word_start(c->s, w) || lower(c->s[w]) != lower(c->t[ti])) continue;
        u32 len = 0;
        while (ti + len < c->n && w + len < c->slen && lower(c->s[w + len]) == lower(c->t[ti + len])) ++len;
        for (u32 l = len; l >= 1; --l) {
            if (!c->budget) return 0;
            --c->budget;
            for (u32 k = 0; k < l; ++k) c->pos[ti + k] = w + k;
            const u32 r = chunks_from(c, ti + l, w + l, pieces + 1);
            if (r) return r;
        }
    }
    return 0;
}

// ---- typos: a neighboring key or two swapped letters ----

// QWERTY rows; each row sits half a key right of the one above, so key (r, c) touches (r - 1, c / c + 1) and
// (r + 1, c - 1 / c).
const char* const ROWS[4] = { "1234567890-=", "qwertyuiop[]", "asdfghjkl;'", "zxcvbnm,./" };

bool key_pos(char ch, int* r, int* c) {
    ch = lower(ch);
    for (int i = 0; i < 4; ++i)
        if (const char* p = strchr(ROWS[i], ch); p && ch) {
            *r = i;
            *c = (int)(p - ROWS[i]);
            return true;
        }
    return false;
}

bool keys_near(char a, char b) {
    int ra, ca, rb, cb;
    if (!key_pos(a, &ra, &ca) || !key_pos(b, &rb, &cb)) return false;
    if (ra == rb) return ca - cb == 1 || cb - ca == 1;
    if (rb == ra - 1) return cb == ca || cb == ca + 1;
    if (rb == ra + 1) return cb == ca - 1 || cb == ca;
    return false;
}

// t read as the text of s from word start `start`, with typos, each counting one: a neighboring key, two swapped
// neighbors, a letter of s left out ("setings"; not the word's first) and a letter typed twice ("zooom"). Keeps the
// fewest typos found (≤ max) and where in s the match ends. Exact letters are tried first; a branch stops as soon as
// it can't beat the best so far or the step budget is spent.
struct Align {
    const char* s;
    u32 slen;
    const char* t;
    u32 n;
    u32 start;
    u32 max;
    u32 best;                           // max + 1 = none yet
    u32 best_end;
    u32 budget;                         // steps left: bounds the search for long words against long labels
};

void align(Align* a, u32 k, u32 j, u32 typos) {
    if (typos > a->max || typos >= a->best || !a->budget) return;
    --a->budget;
    if (k == a->n) {
        a->best = typos;
        a->best_end = j;
        return;
    }
    const char c = lower(a->t[k]);
    const bool more = j < a->slen;
    if (more && c == lower(a->s[j])) {
        align(a, k + 1, j + 1, typos);
        if (a->best <= typos) return;   // the other branches all cost one more
    }
    if (more && keys_near(c, a->s[j])) align(a, k + 1, j + 1, typos + 1);
    if (k + 1 < a->n && j + 1 < a->slen && c == lower(a->s[j + 1]) && lower(a->t[k + 1]) == lower(a->s[j]))
        align(a, k + 2, j + 2, typos + 1);
    if (more && j > a->start) align(a, k, j + 1, typos + 1);
    if (k > 0 && c == lower(a->t[k - 1])) align(a, k + 1, j, typos + 1);
}

// Fewest typos of t against a word start of s (≤ max), with the matched bytes [*at, *at + *len); max + 1 when none.
u32 find_typo(const char* s, u32 slen, const char* t, u32 n, u32 max, u32* at, u32* len) {
    u32 best = max + 1, budget = 1024;          // shared by all word starts of s
    for (u32 i = 0; i < slen && best > 1 && budget; ++i) {
        if (!word_start(s, i)) continue;
        Align a = { s, slen, t, n, i, best - 1, best, 0, budget };
        align(&a, 0, i, 0);
        budget = a.budget;
        if (a.best < best) {
            best = a.best;
            *at = i;
            *len = a.best_end - i;
        }
    }
    return best;
}

u32 typos_allowed(u32 n) { return n >= 8 ? 2 : n >= 4 ? 1 : 0; }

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
        // 1. A substring of the label.
        u32 at = 0;
        const u8 q = find_best(label, llen, t, n, &at, true);
        if (q) {
            static const i32 BY_QUALITY[4] = { 0, 40, 80, 100 };
            score += BY_QUALITY[q] + (i32)n * 2;
            mark(hl, at, n);
            continue;
        }
        // 2. A word of the group / keywords starting with it.
        if (find_best(extra, elen, t, n, &at, false)) {
            score += 30;
            continue;
        }
        // 3. Starts of label words ("sac", "zoin"): fewer pieces score higher.
        if (n >= 2) {
            u32 pos[PAL_TOKEN_MAX];
            Chunks c = { label, llen, t, n, pos, 1024 };
            const u32 pieces = chunks_from(&c, 0, 0, 0);
            if (pieces) {
                score += pieces <= 4 ? 64 - (i32)pieces * 6 : 36;
                for (u32 k = 0; k < n; ++k) mark(hl, pos[k], 1);
                continue;
            }
        }
        // 4. A typo: a word start of the label, else of the keywords, off by neighboring keys / a swap.
        const u32 max = typos_allowed(n);
        if (!max) return -1;
        u32 len = 0;
        u32 ty = find_typo(label, llen, t, n, max, &at, &len);
        if (ty <= max) {
            score += 44 - (i32)ty * 12 + (i32)n;
            mark(hl, at, len);
            continue;
        }
        ty = find_typo(extra, elen, t, n, max, &at, &len);
        if (ty > max) return -1;
        score += 20 - (i32)ty * 6;
    }
    if (!words) return 0;
    // The whole query at the start of the label ("zoom in" → "Zoom in"), an exact label, shorter labels.
    u32 qlen = (u32)strlen(query);
    while (qlen && (query[qlen - 1] == ' ' || query[qlen - 1] == '\t')) --qlen;
    const char* q0 = query;
    while (*q0 == ' ' || *q0 == '\t') {
        ++q0;
        --qlen;
    }
    if (qlen <= llen && eq_at(label, 0, q0, qlen)) score += qlen == llen ? 80 : 50;
    score += llen < 64 ? (i32)(64 - llen) / 8 : 0;
    return score;
}
