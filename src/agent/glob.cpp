// Pure path normalization, glob / wildcard matching and the regex subset (see glob.h).
#include "agent/glob.h"
#include "zc/str.h"
#include <stdlib.h>
#include <string.h>

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool is_sep(char c) { return c == '/' || c == '\\'; }
static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Decodes one UTF-8 code point (invalid bytes decode as themselves, length 1).
static u32 utf8_next(const char* s, u32 len, u32* adv) {
    const u8 c = (u8)s[0];
    u32 n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (n > len) n = 1;
    for (u32 i = 1; i < n; ++i)
        if (((u8)s[i] & 0xC0) != 0x80) n = 1;
    *adv = n;
    if (n == 1) return c;
    u32 cp = c & (0x7F >> n);
    for (u32 i = 1; i < n; ++i) cp = (cp << 6) | ((u8)s[i] & 0x3F);
    return cp;
}

// ---- paths ----

bool path_resolve(const char* base, const char* path, char* out, u32 cap) {
    if (!path || !*path || !cap) return false;
    const size_t plen = strlen(path);
    if (plen >= PATH_CAP) return false;
    char p[PATH_CAP];
    for (size_t i = 0; i <= plen; ++i) {
        const char c = path[i];
        if (c && ((u8)c < 0x20 || strchr("<>\"|?*", c))) {
            // "\\?\" is the only place a '?' may appear.
            if (!(c == '?' && i == 2 && is_sep(path[0]) && is_sep(path[1]) && is_sep(path[3]))) return false;
        }
        p[i] = c == '/' ? '\\' : c;
    }
    const char* s = p;
    if (!strncmp(s, "\\\\.\\", 4)) return false;
    char unc_buf[PATH_CAP];
    if (!strncmp(s, "\\\\?\\", 4)) {
        if (!_strnicmp(s + 4, "UNC\\", 4)) {
            unc_buf[0] = '\\';
            str_copy(unc_buf + 1, PATH_CAP - 1, s + 7);
            s = unc_buf;
        } else {
            s += 4;
        }
    }
    // Assemble "prefix" (C: or \\server\share) and the component list text.
    char full[PATH_CAP * 2];
    if (is_alpha(s[0]) && s[1] == ':') {
        if (s[2] != '\\') return false;     // drive-relative
        str_copy(full, sizeof(full), s);
    } else if (s[0] == '\\' && s[1] == '\\') {
        str_copy(full, sizeof(full), s);
    } else if (s == p && path[0] == '/' && is_alpha(path[1]) && (path[2] == '/' || path[2] == 0)) {
        full[0] = (char)(path[1] & ~0x20);  // Git Bash "/c/x"
        full[1] = ':';
        full[2] = '\\';
        str_copy(full + 3, sizeof(full) - 3, path[2] ? s + 3 : "");
    } else {
        if (!base || !*base) return false;
        str_copy(full, sizeof(full), base);
        str_append(full, sizeof(full), "\\");
        str_append(full, sizeof(full), s[0] == '\\' ? s + 1 : s);
    }

    u32 n = 0;
    const char* rest;
    if (full[0] == '\\') {      // UNC: \\server\share
        const char* server = full + 2;
        const char* e1 = strchr(server, '\\');
        if (!e1 || e1 == server) return false;
        const char* share = e1 + 1;
        const char* e2 = strchr(share, '\\');
        const u32 plen2 = (u32)(e2 ? e2 - full : strlen(full));
        if (plen2 == (u32)(share - full) || plen2 + 1 >= cap) return false;
        memcpy(out, full, plen2);
        n = plen2;
        rest = full + plen2;
    } else {
        if (cap < 4) return false;
        out[0] = (char)(full[0] & ~0x20);
        out[1] = ':';
        n = 2;
        rest = full + 2;
    }
    const u32 prefix_len = n;
    while (*rest) {
        while (*rest == '\\') ++rest;
        if (!*rest) break;
        const char* e = rest;
        while (*e && *e != '\\') ++e;
        const u32 len = (u32)(e - rest);
        if (len == 1 && rest[0] == '.') {
        } else if (len == 2 && rest[0] == '.' && rest[1] == '.') {
            if (n == prefix_len) return false;
            while (n > prefix_len && out[n - 1] != '\\') --n;
            --n;
        } else {
            for (u32 i = 0; i < len; ++i)
                if (rest[i] == ':') return false;
            if (n + 1 + len + 1 > cap) return false;
            out[n++] = '\\';
            memcpy(out + n, rest, len);
            n += len;
        }
        rest = e;
    }
    if (n == prefix_len) {
        if (n + 2 > cap) return false;
        out[n++] = '\\';
    }
    out[n] = 0;
    return true;
}

bool path_equal(const char* a, const char* b) {
    for (;; ++a, ++b) {
        if (lower(*a) != lower(*b)) return false;
        if (!*a) return true;
    }
}

static u32 root_len(const char* root) {
    u32 n = (u32)strlen(root);
    if (n && root[n - 1] == '\\') --n;
    return n;
}

bool path_inside(const char* path, const char* root) {
    if (!root || !*root || !path) return false;
    const u32 n = root_len(root);
    for (u32 i = 0; i < n; ++i)
        if (lower(path[i]) != lower(root[i])) return false;
    return path[n] == 0 || path[n] == '\\';
}

bool path_relative(const char* root, const char* path, char* out, u32 cap) {
    if (!path_inside(path, root)) return false;
    const char* r = path + root_len(root);
    while (*r == '\\') ++r;
    if (!*r) return str_copy(out, cap, ".") > 0;
    const u32 n = str_copy(out, cap, r);
    for (u32 i = 0; i < n; ++i)
        if (out[i] == '\\') out[i] = '/';
    return true;
}

// ---- glob ----

namespace {
constexpr u32 GLOB_MAX_SEGS = 128;
constexpr u32 GLOB_MAX_EXPANSIONS = 256;
struct Seg { const char* s; u32 len; };
}  // namespace

static bool chars_eq(u32 a, u32 b, bool icase) {
    if (a == b) return true;
    return icase && a < 128 && b < 128 && lower((char)a) == lower((char)b);
}

// Parses a [...] class at p (p[0] == '['); returns its length or 0 when unterminated (then '[' is a literal).
static u32 class_match(const char* p, u32 plen, u32 cp, bool icase, bool* matched) {
    u32 i = 1;
    bool neg = false;
    if (i < plen && (p[i] == '!' || p[i] == '^')) { neg = true; ++i; }
    bool hit = false;
    bool first = true;
    while (i < plen && (p[i] != ']' || first)) {
        first = false;
        u32 adv;
        const u32 lo = utf8_next(p + i, plen - i, &adv);
        i += adv;
        u32 hi = lo;
        if (i + 1 < plen && p[i] == '-' && p[i + 1] != ']') {
            hi = utf8_next(p + i + 1, plen - i - 1, &adv);
            i += 1 + adv;
        }
        if (cp >= lo && cp <= hi) hit = true;
        if (icase && cp < 128) {
            const u32 lc = (u32)lower((char)cp), uc = lc >= 'a' && lc <= 'z' ? lc - 32 : lc;
            if ((lc >= lo && lc <= hi) || (uc >= lo && uc <= hi)) hit = true;
        }
    }
    if (i >= plen) return 0;
    *matched = hit != neg;
    return i + 1;
}

// One segment: `*`, `?`, classes; greedy with a single backtrack point (correct for these operators).
static bool seg_match(const char* p, u32 plen, const char* s, u32 slen, bool icase) {
    u32 pi = 0, si = 0, star_p = 0xFFFFFFFFu, star_s = 0;
    while (si < slen) {
        if (pi < plen && p[pi] == '*') {
            while (pi < plen && p[pi] == '*') ++pi;
            star_p = pi;
            star_s = si;
            continue;
        }
        u32 sadv;
        const u32 cp = utf8_next(s + si, slen - si, &sadv);
        if (pi < plen) {
            if (p[pi] == '?') { ++pi; si += sadv; continue; }
            if (p[pi] == '[') {
                bool m = false;
                const u32 n = class_match(p + pi, plen - pi, cp, icase, &m);
                if (n && m) { pi += n; si += sadv; continue; }
                if (n) goto backtrack;
            }
            u32 padv;
            const u32 pc = utf8_next(p + pi, plen - pi, &padv);
            if (chars_eq(pc, cp, icase)) { pi += padv; si += sadv; continue; }
        }
    backtrack:
        if (star_p == 0xFFFFFFFFu) return false;
        pi = star_p;
        utf8_next(s + star_s, slen - star_s, &sadv);
        star_s += sadv;
        si = star_s;
    }
    while (pi < plen && p[pi] == '*') ++pi;
    return pi == plen;
}

static u32 split_segs(const char* s, Seg* segs) {
    u32 n = 0;
    while (*s) {
        while (is_sep(*s)) ++s;
        if (!*s) break;
        const char* e = s;
        while (*e && !is_sep(*e)) ++e;
        if (!(e - s == 1 && s[0] == '.')) {
            if (n == GLOB_MAX_SEGS) return 0xFFFFFFFFu;
            segs[n++] = { s, (u32)(e - s) };
        }
        s = e;
    }
    return n;
}

static bool glob_match_plain(const char* pattern, const char* path, bool icase) {
    Seg ps[GLOB_MAX_SEGS], ss[GLOB_MAX_SEGS];
    const u32 pn = split_segs(pattern, ps), sn = split_segs(path, ss);
    if (pn == 0xFFFFFFFFu || sn == 0xFFFFFFFFu) return false;
    // ok[i][j]: pattern segments i.. match path segments j.. (bottom-up).
    static_assert(GLOB_MAX_SEGS <= 128, "bitset width");
    u8 ok[GLOB_MAX_SEGS + 1][GLOB_MAX_SEGS + 1];
    for (u32 j = 0; j <= sn; ++j) ok[pn][j] = j == sn;
    for (u32 i = pn; i-- > 0;) {
        const bool dstar = ps[i].len == 2 && ps[i].s[0] == '*' && ps[i].s[1] == '*';
        for (u32 j = sn + 1; j-- > 0;) {
            if (dstar) ok[i][j] = ok[i + 1][j] || (j < sn && ok[i][j + 1]);
            else ok[i][j] = j < sn && ok[i + 1][j + 1] && seg_match(ps[i].s, ps[i].len, ss[j].s, ss[j].len, icase);
        }
    }
    return ok[0][0];
}

// Expands the first {a,b} group and recurses; plain patterns go to the matcher.
static bool glob_expand(const char* pattern, const char* path, bool icase, u32* budget) {
    if (!*budget) return false;
    --*budget;
    const char* open = nullptr;
    for (const char* q = pattern; *q; ++q)
        if (*q == '{') { open = q; break; }
    const char* close = nullptr;
    if (open) {
        u32 depth = 0;
        for (const char* q = open; *q; ++q) {
            if (*q == '{') ++depth;
            else if (*q == '}' && --depth == 0) { close = q; break; }
        }
    }
    if (!close) return glob_match_plain(pattern, path, icase);
    char buf[PATH_CAP];
    const u32 pre = (u32)(open - pattern);
    const char* opt = open + 1;
    u32 depth = 0;
    for (const char* q = opt;; ++q) {
        if (*q == '{') ++depth;
        else if (*q == '}' && depth) --depth;
        else if ((*q == ',' && !depth) || q == close) {
            const u32 olen = (u32)(q - opt), slen = (u32)strlen(close + 1);
            if (pre + olen + slen + 1 > sizeof(buf)) return false;
            memcpy(buf, pattern, pre);
            memcpy(buf + pre, opt, olen);
            memcpy(buf + pre + olen, close + 1, slen + 1);
            if (glob_expand(buf, path, icase, budget)) return true;
            if (q == close) break;
            opt = q + 1;
        }
    }
    return false;
}

bool glob_match(const char* pattern, const char* path, u32 flags) {
    if (!pattern || !path || strlen(pattern) >= PATH_CAP) return false;
    u32 budget = GLOB_MAX_EXPANSIONS;
    return glob_expand(pattern, path, !(flags & GLOB_CASE), &budget);
}

bool glob_has_magic(const char* pattern) { return strpbrk(pattern, "*?[{") != nullptr; }

u32 glob_literal_prefix(const char* pattern, char* out, u32 cap) {
    if (!cap) return 0;
    out[0] = 0;
    u32 n = 0;
    const char* s = pattern;
    for (;;) {
        while (is_sep(*s)) ++s;
        const char* e = s;
        while (*e && !is_sep(*e)) ++e;
        if (!*e) break;     // last segment (file part) is never included
        bool magic = false;
        for (const char* q = s; q < e; ++q)
            if (strchr("*?[{", *q)) magic = true;
        if (magic) break;
        const u32 len = (u32)(e - s);
        if (!(len == 1 && s[0] == '.')) {
            if (n + len + 2 > cap) break;
            if (n) out[n++] = '/';
            memcpy(out + n, s, len);
            n += len;
            out[n] = 0;
        }
        s = e;
    }
    return n;
}

bool wild_match(const char* p, const char* s) {
    const char* star_p = nullptr;
    const char* star_s = nullptr;
    while (*s) {
        if (*p == '*') {
            while (*p == '*') ++p;
            star_p = p;
            star_s = s;
            continue;
        }
        if (*p && (*p == '?' || *p == *s)) {
            if (*p == '?') {
                u32 adv;
                utf8_next(s, (u32)strnlen(s, 4), &adv);
                s += adv;
                ++p;
            } else {
                ++p;
                ++s;
            }
            continue;
        }
        if (!star_p) return false;
        p = star_p;
        s = ++star_s;
    }
    while (*p == '*') ++p;
    return !*p;
}

// ---- regex: parse into a small AST, compile to Pike VM instructions ----

namespace {
enum ReOp : u8 { RO_CHAR, RO_ANY, RO_CLASS, RO_SPLIT, RO_JMP, RO_MATCH, RO_BOL, RO_EOL, RO_WORDB, RO_NWORDB };
enum ReNodeKind : u8 { RN_EMPTY, RN_CHAR, RN_ANY, RN_CLASS, RN_BOL, RN_EOL, RN_WORDB, RN_NWORDB, RN_CAT, RN_ALT, RN_REP };
constexpr u32 RE_MAX_NODES = 1024;
constexpr u32 RE_INF = 0xFFFFFFFFu;

struct ReNode {
    u8 kind, neg;
    u32 a, b;           // children (CAT / ALT), child (REP); CHAR: code point; CLASS: first range, count
    u32 min, max;
};

struct ReParser {
    const char* p;
    const char* end;
    Regex* re;
    ReNode nodes[RE_MAX_NODES];
    u32 nnodes;
    const char* err;
    u32 depth;
};
}  // namespace

static u32 re_node(ReParser* ps, u8 kind, u32 a = 0, u32 b = 0) {
    if (ps->nnodes == RE_MAX_NODES) { ps->err = "pattern too complex"; return 0; }
    ReNode* n = &ps->nodes[ps->nnodes];
    *n = {};
    n->kind = kind;
    n->a = a;
    n->b = b;
    return ps->nnodes++;
}

static bool re_add_range(ReParser* ps, u32 lo, u32 hi) {
    if (ps->re->nranges == RE_MAX_RANGES) { ps->err = "pattern too complex"; return false; }
    ps->re->ranges[ps->re->nranges++] = { lo, hi };
    return true;
}

// \d \w \s as ranges (ASCII); negated forms are handled by the caller.
static bool re_add_shorthand(ReParser* ps, char c) {
    switch (c) {
    case 'd': return re_add_range(ps, '0', '9');
    case 'w': return re_add_range(ps, '0', '9') && re_add_range(ps, 'A', 'Z') && re_add_range(ps, 'a', 'z') && re_add_range(ps, '_', '_');
    case 's': return re_add_range(ps, ' ', ' ') && re_add_range(ps, '\t', '\r');
    }
    return false;
}

static u32 re_escape_char(char c) {
    switch (c) {
    case 't': return '\t';
    case 'n': return '\n';
    case 'r': return '\r';
    case 'f': return '\f';
    case 'v': return '\v';
    case '0': return 0;
    }
    return (u8)c;
}

static u32 re_parse_alt(ReParser* ps);

static u32 re_parse_class(ReParser* ps) {
    ++ps->p;    // '['
    const u32 first = ps->re->nranges;
    bool neg = false;
    if (ps->p < ps->end && *ps->p == '^') { neg = true; ++ps->p; }
    bool initial = true;
    while (ps->p < ps->end && (*ps->p != ']' || initial)) {
        initial = false;
        u32 lo;
        if (*ps->p == '\\' && ps->p + 1 < ps->end) {
            const char e = ps->p[1];
            ps->p += 2;
            if (e == 'd' || e == 'w' || e == 's') {
                if (!re_add_shorthand(ps, e)) return 0;
                continue;
            }
            lo = re_escape_char(e);
        } else {
            u32 adv;
            lo = utf8_next(ps->p, (u32)(ps->end - ps->p), &adv);
            ps->p += adv;
        }
        u32 hi = lo;
        if (ps->p + 1 < ps->end && *ps->p == '-' && ps->p[1] != ']') {
            ++ps->p;
            u32 adv;
            if (*ps->p == '\\' && ps->p + 1 < ps->end) { hi = re_escape_char(ps->p[1]); ps->p += 2; }
            else { hi = utf8_next(ps->p, (u32)(ps->end - ps->p), &adv); ps->p += adv; }
            if (hi < lo) { ps->err = "bad character range"; return 0; }
        }
        if (!re_add_range(ps, lo, hi)) return 0;
    }
    if (ps->p >= ps->end) { ps->err = "missing ]"; return 0; }
    ++ps->p;
    const u32 n = re_node(ps, RN_CLASS, first, ps->re->nranges - first);
    ps->nodes[n].neg = neg;
    return n;
}

static u32 re_parse_atom(ReParser* ps) {
    const char c = *ps->p;
    if (c == '(') {
        ++ps->p;
        if (ps->end - ps->p >= 2 && ps->p[0] == '?' && ps->p[1] == ':') ps->p += 2;
        else if (ps->p < ps->end && *ps->p == '?') { ps->err = "lookaround / named groups are not supported"; return 0; }
        if (++ps->depth > 32) { ps->err = "groups nested too deeply"; return 0; }
        const u32 n = re_parse_alt(ps);
        --ps->depth;
        if (ps->err) return 0;
        if (ps->p >= ps->end || *ps->p != ')') { ps->err = "missing )"; return 0; }
        ++ps->p;
        return n;
    }
    if (c == '[') return re_parse_class(ps);
    ++ps->p;
    if (c == '.') return re_node(ps, RN_ANY);
    if (c == '^') return re_node(ps, RN_BOL);
    if (c == '$') return re_node(ps, RN_EOL);
    if (c == '\\') {
        if (ps->p >= ps->end) { ps->err = "trailing backslash"; return 0; }
        const char e = *ps->p++;
        if (e == 'b') return re_node(ps, RN_WORDB);
        if (e == 'B') return re_node(ps, RN_NWORDB);
        if (e >= '1' && e <= '9') { ps->err = "backreferences are not supported"; return 0; }
        if (e == 'd' || e == 'w' || e == 's' || e == 'D' || e == 'W' || e == 'S') {
            const u32 first = ps->re->nranges;
            if (!re_add_shorthand(ps, (char)(e | 0x20))) return 0;
            const u32 n = re_node(ps, RN_CLASS, first, ps->re->nranges - first);
            ps->nodes[n].neg = e < 'a';
            return n;
        }
        return re_node(ps, RN_CHAR, re_escape_char(e));
    }
    if (c == '*' || c == '+' || c == '?' || c == '{') { ps->err = "quantifier without a target"; return 0; }
    --ps->p;
    u32 adv;
    const u32 cp = utf8_next(ps->p, (u32)(ps->end - ps->p), &adv);
    ps->p += adv;
    return re_node(ps, RN_CHAR, cp);
}

static bool re_parse_count(ReParser* ps, u32* out) {
    u32 v = 0, digits = 0;
    while (ps->p < ps->end && *ps->p >= '0' && *ps->p <= '9') {
        v = v * 10 + (u32)(*ps->p++ - '0');
        if (++digits > 4) return false;
    }
    *out = v;
    return digits > 0;
}

static u32 re_parse_repeat(ReParser* ps) {
    u32 atom = re_parse_atom(ps);
    while (!ps->err && ps->p < ps->end) {
        u32 mn, mx;
        const char c = *ps->p;
        if (c == '*') { mn = 0; mx = RE_INF; ++ps->p; }
        else if (c == '+') { mn = 1; mx = RE_INF; ++ps->p; }
        else if (c == '?') { mn = 0; mx = 1; ++ps->p; }
        else if (c == '{') {
            const char* save = ps->p++;
            if (!re_parse_count(ps, &mn)) { ps->p = save; break; }
            mx = mn;
            if (ps->p < ps->end && *ps->p == ',') {
                ++ps->p;
                if (!re_parse_count(ps, &mx)) mx = RE_INF;
            }
            if (ps->p >= ps->end || *ps->p != '}') { ps->p = save; break; }
            ++ps->p;
            if (mx < mn || mn > 100 || (mx != RE_INF && mx > 100)) { ps->err = "bad repetition count (max 100)"; return 0; }
        } else break;
        if (ps->p < ps->end && (*ps->p == '?' || *ps->p == '+')) ++ps->p;    // lazy / possessive: same answer
        const u32 n = re_node(ps, RN_REP, atom);
        ps->nodes[n].min = mn;
        ps->nodes[n].max = mx;
        atom = n;
    }
    return atom;
}

static u32 re_parse_cat(ReParser* ps) {
    u32 left = RE_INF;
    while (!ps->err && ps->p < ps->end && *ps->p != '|' && *ps->p != ')') {
        const u32 r = re_parse_repeat(ps);
        left = left == RE_INF ? r : re_node(ps, RN_CAT, left, r);
    }
    return left == RE_INF ? re_node(ps, RN_EMPTY) : left;
}

static u32 re_parse_alt(ReParser* ps) {
    u32 left = re_parse_cat(ps);
    while (!ps->err && ps->p < ps->end && *ps->p == '|') {
        ++ps->p;
        const u32 r = re_parse_cat(ps);
        left = re_node(ps, RN_ALT, left, r);
    }
    return left;
}

static u32 re_emit(Regex* re, u8 op, u32 x = 0, u32 y = 0, u8 neg = 0) {
    if (re->ninst == RE_MAX_INST) return RE_INF;
    re->inst[re->ninst] = { op, neg, 0, x, y };
    return re->ninst++;
}

static bool re_gen(ReParser* ps, u32 ni, u32 depth) {
    Regex* re = ps->re;
    const ReNode n = ps->nodes[ni];
    if (depth > 200) return false;
    switch (n.kind) {
    case RN_EMPTY: return true;
    case RN_CHAR: return re_emit(re, RO_CHAR, n.a) != RE_INF;
    case RN_ANY: return re_emit(re, RO_ANY) != RE_INF;
    case RN_CLASS: return re_emit(re, RO_CLASS, n.a, n.b, n.neg) != RE_INF;
    case RN_BOL: return re_emit(re, RO_BOL) != RE_INF;
    case RN_EOL: return re_emit(re, RO_EOL) != RE_INF;
    case RN_WORDB: return re_emit(re, RO_WORDB) != RE_INF;
    case RN_NWORDB: return re_emit(re, RO_NWORDB) != RE_INF;
    case RN_CAT: return re_gen(ps, n.a, depth + 1) && re_gen(ps, n.b, depth + 1);
    case RN_ALT: {
        const u32 split = re_emit(re, RO_SPLIT);
        if (split == RE_INF) return false;
        re->inst[split].x = re->ninst;
        if (!re_gen(ps, n.a, depth + 1)) return false;
        const u32 jmp = re_emit(re, RO_JMP);
        if (jmp == RE_INF) return false;
        re->inst[split].y = re->ninst;
        if (!re_gen(ps, n.b, depth + 1)) return false;
        re->inst[jmp].x = re->ninst;
        return true;
    }
    case RN_REP: {
        for (u32 i = 0; i < n.min; ++i)
            if (!re_gen(ps, n.a, depth + 1)) return false;
        if (n.max == RE_INF) {
            const u32 split = re_emit(re, RO_SPLIT);
            if (split == RE_INF) return false;
            re->inst[split].x = re->ninst;
            if (!re_gen(ps, n.a, depth + 1)) return false;
            if (re_emit(re, RO_JMP, split) == RE_INF) return false;
            re->inst[split].y = re->ninst;
            return true;
        }
        u32 splits[100];
        const u32 opt = n.max - n.min;
        for (u32 i = 0; i < opt; ++i) {
            splits[i] = re_emit(re, RO_SPLIT);
            if (splits[i] == RE_INF) return false;
            re->inst[splits[i]].x = re->ninst;
            if (!re_gen(ps, n.a, depth + 1)) return false;
        }
        for (u32 i = 0; i < opt; ++i) re->inst[splits[i]].y = re->ninst;
        return true;
    }
    }
    return false;
}

bool re_compile(Regex* re, const char* pattern, bool icase, char* err, u32 cap) {
    re->ninst = re->nranges = 0;
    re->icase = icase;
    re->gen = 0;
    memset(re->mark, 0, sizeof(re->mark));
    ReParser* ps = (ReParser*)malloc(sizeof(ReParser));
    if (!ps) { str_copy(err, cap, "out of memory"); return false; }
    ps->p = pattern;
    ps->end = pattern + strlen(pattern);
    ps->re = re;
    ps->nnodes = 0;
    ps->err = nullptr;
    ps->depth = 0;
    const u32 root = re_parse_alt(ps);
    if (!ps->err && ps->p < ps->end) ps->err = "unmatched )";
    if (!ps->err && (!re_gen(ps, root, 0) || re_emit(re, RO_MATCH) == RE_INF)) ps->err = "pattern too complex";
    const bool ok = !ps->err;
    if (!ok) str_copy(err, cap, ps->err);
    free(ps);
    return ok;
}

static bool is_word(u32 c) { return c == '_' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static bool re_class_has(const Regex* re, const ReInst& in, u32 c) {
    bool hit = false;
    for (u32 i = 0; i < in.y && !hit; ++i) {
        const ReRange r = re->ranges[in.x + i];
        if (c >= r.lo && c <= r.hi) hit = true;
        else if (re->icase && c < 128) {
            const u32 lc = (u32)lower((char)c), uc = lc >= 'a' && lc <= 'z' ? lc - 32 : lc;
            hit = (lc >= r.lo && lc <= r.hi) || (uc >= r.lo && uc <= r.hi);
        }
    }
    return hit != (in.neg != 0);
}

// Adds pc (following jumps / splits / assertions at this position) to the list. Iterative with an explicit stack.
static bool re_add(Regex* re, u16* list, u32* count, u32 pc0, u32 prev, u32 cur, bool at_start, bool at_end) {
    u16 stack[2 * RE_MAX_INST + 2];     // each pc is expanded once per generation and pushes at most 2
    u32 sp = 0;
    stack[sp++] = (u16)pc0;
    while (sp) {
        const u32 pc = stack[--sp];
        if (re->mark[pc] == re->gen) continue;
        re->mark[pc] = re->gen;
        const ReInst& in = re->inst[pc];
        switch (in.op) {
        case RO_JMP: stack[sp++] = (u16)in.x; break;
        case RO_SPLIT:
            stack[sp++] = (u16)in.y;
            stack[sp++] = (u16)in.x;
            break;
        case RO_BOL: if (at_start) stack[sp++] = (u16)(pc + 1); break;
        case RO_EOL: if (at_end) stack[sp++] = (u16)(pc + 1); break;
        case RO_WORDB:
        case RO_NWORDB: {
            const bool b = (!at_start && is_word(prev)) != (!at_end && is_word(cur));
            if (b == (in.op == RO_WORDB)) stack[sp++] = (u16)(pc + 1);
            break;
        }
        case RO_MATCH: return true;
        default: list[(*count)++] = (u16)pc; break;
        }
    }
    return false;
}

bool re_search(Regex* re, const char* s, u32 len) {
    u32 counts[2] = { 0, 0 };
    u32 which = 0;
    u32 prev = 0;
    u32 pos = 0;
    for (;;) {
        const bool at_end = pos >= len;
        u32 adv = 0;
        const u32 cur = at_end ? 0 : utf8_next(s + pos, len - pos, &adv);
        ++re->gen;
        if (re->gen == 0) { memset(re->mark, 0, sizeof(re->mark)); re->gen = 1; }
        // Threads carried from the previous step were already added under the previous generation; re-add them so
        // assertions see this position, then start a new thread here (unanchored search).
        u16* cl = re->list[which];
        u16* nl = re->list[which ^ 1];
        u32 nc = 0;
        for (u32 i = 0; i < counts[which]; ++i)
            if (re_add(re, nl, &nc, cl[i], prev, cur, pos == 0, at_end)) return true;
        if (re_add(re, nl, &nc, 0, prev, cur, pos == 0, at_end)) return true;
        if (at_end) return false;
        // Step: every thread consumes `cur`.
        u32 kept = 0;
        for (u32 i = 0; i < nc; ++i) {
            const ReInst& in = re->inst[nl[i]];
            bool ok = false;
            if (in.op == RO_CHAR) ok = chars_eq(in.x, cur, re->icase);
            else if (in.op == RO_ANY) ok = cur != '\n';
            else if (in.op == RO_CLASS) ok = re_class_has(re, in, cur);
            if (ok) cl[kept++] = (u16)(nl[i] + 1);
        }
        counts[which] = kept;
        prev = cur;
        pos += adv;
    }
}
