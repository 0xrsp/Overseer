// Markdown inline parser (text/markdown.h): tokenize (text, code spans, delimiter runs, brackets, breaks), match
// emphasis with CommonMark's delimiter algorithm (openers_bottom keeps it linear), then flatten the tokens into
// styled spans. No recursion; links are flat (no links inside links).
#include "core/str.h"
#include "text/markdown_internal.h"
#include <string.h>

enum TokKind : u8 { T_TEXT, T_CODE, T_DELIM, T_SOFT, T_HARD, T_LINK_OPEN, T_LINK_CLOSE };

struct MdToken {
    u8 kind;
    char ch;                // delimiter char
    u8 can_open, can_close;
    u8 orig;                // delimiter run length
    u8 bracket;             // T_TEXT "[" = 1, "![" = 2
    u8 active;              // bracket can still form a link
    u8 in_list;             // delimiter is in the delimiter list
    u8 opens[3], closes[3]; // em, strong, strike
    u32 off, len;           // text in buf (delimiters: the unmatched rest)
    i32 prev, next;         // delimiter list
    i32 delim_bottom;       // bracket: delimiter list tail when it was pushed
    u32 link;               // T_LINK_OPEN: link index + 1
};

void md_scratch_free(MdScratch* s) {
    vec_free(&s->line);
    vec_free(&s->para);
    vec_free(&s->tokens);
    vec_free(&s->brackets);
}

namespace {
struct InlineParser {
    MdDoc* d;
    MdScratch* s;
    const char* p;
    u32 len;
    i32 dhead, dtail;
    bool ok;
    u32 deactivated;        // brackets[0..deactivated): every "[" already inactive (a link closed above them)
};
}  // namespace

static constexpr u32 MAX_DELIM_RUN = 64;
static constexpr u32 MAX_MATCH_STEPS = 1u << 20;     // emphasis matching work per leaf
static constexpr u32 MAX_CODE_RUN = 32;              // longer backtick runs are text (keeps code spans linear)
static constexpr u32 MAX_TITLE = 1024;               // link titles longer than this are no title (no link)

// Bytes that need a look: everything else is copied as text in runs.
static bool is_special(u8 c) {
    switch (c) {
        case '\n': case '\\': case '`': case '*': case '_': case '~': case '[': case ']': case '!': case '<': case '&':
        case 'h': case 'w':
            return true;
    }
    return false;
}

static MdToken* tok(InlineParser* ip, i32 i) { return &ip->s->tokens.data[i]; }

static MdToken* push_tok(InlineParser* ip, u8 kind) {
    MdToken* t = vec_push(&ip->s->tokens);
    if (!t) {
        ip->ok = false;
        return nullptr;
    }
    t->kind = kind;
    t->prev = t->next = t->delim_bottom = -1;
    t->off = ip->d->buf.count;
    return t;
}

static void put_text(InlineParser* ip, const char* t, u32 n) {
    if (!n) return;
    const u32 off = ip->d->buf.count;
    if (!vec_append(&ip->d->buf, t, n)) {
        ip->ok = false;
        return;
    }
    Vec<MdToken>* v = &ip->s->tokens;
    MdToken* last = v->count ? &v->data[v->count - 1] : nullptr;
    if (last && last->kind == T_TEXT && !last->bracket && last->off + last->len == off) {
        last->len += n;
        return;
    }
    if (MdToken* k = push_tok(ip, T_TEXT)) {
        k->off = off;
        k->len = n;
    }
}

// ---- delimiter list ------------------------------------------------------------------------------------

static void unlink(InlineParser* ip, i32 i) {
    MdToken* t = tok(ip, i);
    if (!t->in_list) return;
    if (t->prev >= 0) tok(ip, t->prev)->next = t->next;
    else ip->dhead = t->next;
    if (t->next >= 0) tok(ip, t->next)->prev = t->prev;
    else ip->dtail = t->prev;
    t->in_list = 0;
}

static void link_delim(InlineParser* ip, i32 i) {
    MdToken* t = tok(ip, i);
    t->prev = ip->dtail;
    t->next = -1;
    t->in_list = 1;
    if (ip->dtail >= 0) tok(ip, ip->dtail)->next = i;
    else ip->dhead = i;
    ip->dtail = i;
}

static i32 first_after(InlineParser* ip, i32 bottom) {
    while (bottom >= 0 && !tok(ip, bottom)->in_list) bottom = tok(ip, bottom)->prev;
    return bottom >= 0 ? tok(ip, bottom)->next : ip->dhead;
}

static int char_index(char c) { return c == '*' ? 0 : c == '_' ? 1 : 2; }

// CommonMark "process emphasis" over the delimiters above `bottom`.
static void process_emphasis(InlineParser* ip, i32 bottom) {
    while (bottom >= 0 && !tok(ip, bottom)->in_list) bottom = tok(ip, bottom)->prev;
    i32 openers_bottom[3][2][3];
    for (auto& a : openers_bottom)
        for (auto& b : a)
            for (i32& c : b) c = bottom;
    u32 steps = 0;
    i32 cur = first_after(ip, bottom);
    while (cur >= 0) {
        MdToken* c = tok(ip, cur);
        if (!c->can_close) {
            cur = c->next;
            continue;
        }
        const int ci = char_index(c->ch), mod = c->orig % 3;
        const i32 limit = openers_bottom[ci][c->can_open ? 1 : 0][mod];
        i32 o = c->prev;
        bool found = false;
        while (o >= 0 && o != bottom && o != limit && ++steps < MAX_MATCH_STEPS) {
            const MdToken* t = tok(ip, o);
            if (t->ch == c->ch && t->can_open) {
                if (c->ch == '~') {
                    if (t->len == c->len) { found = true; break; }
                } else {
                    const bool odd = (t->can_close || c->can_open) && (t->orig + c->orig) % 3 == 0 &&
                                     !(t->orig % 3 == 0 && c->orig % 3 == 0);
                    if (!odd) { found = true; break; }
                }
            }
            o = t->prev;
        }
        if (found) {
            MdToken* t = tok(ip, o);
            const u32 use = c->ch == '~' ? c->len : (t->len >= 2 && c->len >= 2 ? 2 : 1);
            const int k = c->ch == '~' ? 2 : use == 2 ? 1 : 0;
            t->len -= use;
            t->opens[k]++;
            c->off += use;
            c->len -= use;
            c->closes[k]++;
            for (i32 b = t->next; b >= 0 && b != cur;) {
                const i32 nx = tok(ip, b)->next;
                unlink(ip, b);
                b = nx;
            }
            if (t->len == 0) unlink(ip, o);
            if (c->len == 0) {
                const i32 nx = c->next;
                unlink(ip, cur);
                cur = nx;
            }
        } else {
            openers_bottom[ci][c->can_open ? 1 : 0][mod] = c->prev;
            const i32 nx = c->next;
            if (!c->can_open) unlink(ip, cur);
            cur = nx;
        }
        if (steps >= MAX_MATCH_STEPS) break;
    }
    for (i32 b = first_after(ip, bottom); b >= 0;) {
        const i32 nx = tok(ip, b)->next;
        unlink(ip, b);
        b = nx;
    }
}

// ---- scanners ------------------------------------------------------------------------------------------

static void scan_delims(InlineParser* ip, u32* i) {
    const char* p = ip->p;
    const char c = p[*i];
    u32 n = 0;
    while (*i + n < ip->len && p[*i + n] == c) ++n;
    const char before = *i > 0 ? p[*i - 1] : '\n', after = *i + n < ip->len ? p[*i + n] : '\n';
    const bool ws_b = md_is_space(before), ws_a = md_is_space(after);
    const bool pu_b = md_is_punct(before), pu_a = md_is_punct(after);
    const bool left = !ws_a && (!pu_a || ws_b || pu_b);
    const bool right = !ws_b && (!pu_b || ws_a || pu_a);
    bool open = left, close = right;
    if (c == '_') {
        open = left && (!right || pu_b);
        close = right && (!left || pu_a);
    }
    if ((c == '~' && n > 2) || n > MAX_DELIM_RUN || (!open && !close)) {
        put_text(ip, p + *i, n);
        *i += n;
        return;
    }
    MdToken* t = push_tok(ip, T_DELIM);
    if (!t) return;
    t->ch = c;
    t->len = n;
    t->orig = (u8)n;
    t->can_open = open;
    t->can_close = close;
    if (!vec_append(&ip->d->buf, p + *i, n)) ip->ok = false;
    link_delim(ip, (i32)ip->s->tokens.count - 1);
    *i += n;
}

static void scan_code(InlineParser* ip, u32* i, u8* fail) {
    const char* p = ip->p;
    u32 n = 0;
    while (*i + n < ip->len && p[*i + n] == '`') ++n;
    const u32 start = *i + n;
    u32 close = 0;
    bool found = false;
    // A run length that found no closer once never will later: each length scans at most once to the end.
    if (n <= MAX_CODE_RUN && !fail[n]) {
        for (u32 j = start; j < ip->len;) {
            if (p[j] != '`') { ++j; continue; }
            u32 k = 0;
            while (j + k < ip->len && p[j + k] == '`') ++k;
            if (k == n) { close = j; found = true; break; }
            j += k;
        }
        if (!found) fail[n] = 1;
    }
    if (!found) {
        put_text(ip, p + *i, n);
        *i += n;
        return;
    }
    u32 b = start, e = close;
    bool all_space = true;
    for (u32 k = b; k < e; ++k)
        if (p[k] != ' ' && p[k] != '\n') all_space = false;
    if (!all_space && e - b >= 2 && (p[b] == ' ' || p[b] == '\n') && (p[e - 1] == ' ' || p[e - 1] == '\n')) { ++b; --e; }
    MdToken* t = push_tok(ip, T_CODE);
    if (!t) return;
    for (u32 k = b; k < e; ++k)
        if (!vec_push(&ip->d->buf, p[k] == '\n' ? ' ' : p[k])) { ip->ok = false; break; }
    tok(ip, (i32)ip->s->tokens.count - 1)->len = ip->d->buf.count - tok(ip, (i32)ip->s->tokens.count - 1)->off;
    *i = close + n;
}

static void add_link_text(InlineParser* ip, const char* url_prefix, const char* url, u32 url_len, const char* text, u32 text_len) {
    MdLink* lk = vec_push(&ip->d->links);
    if (!lk) { ip->ok = false; return; }
    const u32 idx = ip->d->links.count;
    const u32 plen = (u32)strlen(url_prefix);
    lk->url = ip->d->buf.count;
    lk->url_len = plen + url_len;
    if (!vec_append(&ip->d->buf, url_prefix, plen) || !vec_append(&ip->d->buf, url, url_len)) { ip->ok = false; return; }
    if (MdToken* t = push_tok(ip, T_LINK_OPEN)) t->link = idx;
    put_text(ip, text, text_len);
    push_tok(ip, T_LINK_CLOSE);
}

// <scheme:...> or <user@host>. Returns false when it isn't one.
static bool scan_autolink(InlineParser* ip, u32* i) {
    const char* p = ip->p;
    u32 k = *i + 1;
    const u32 b = k;
    auto alpha = [](char c) { return (c | 0x20) >= 'a' && (c | 0x20) <= 'z'; };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (k < ip->len && alpha(p[k])) {
        u32 s = k + 1;
        while (s < ip->len && s - k < 33 && (alpha(p[s]) || digit(p[s]) || p[s] == '+' || p[s] == '.' || p[s] == '-')) ++s;
        if (s < ip->len && p[s] == ':' && s - k >= 2) {
            u32 e = s + 1;
            while (e < ip->len && p[e] != '>' && p[e] != '<' && (u8)p[e] > ' ') ++e;
            if (e < ip->len && p[e] == '>') {
                add_link_text(ip, "", p + b, e - b, p + b, e - b);
                *i = e + 1;
                return true;
            }
        }
    }
    u32 e = b, at = 0;
    while (e < ip->len && e - b < 256) {
        const char c = p[e];
        if (c == '@' && !at) at = e;
        else if (!(alpha(c) || digit(c) || strchr(".!#$%&'*+/=?^_`{|}~-", c))) break;
        ++e;
    }
    if (at > b && e > at + 1 && e < ip->len && p[e] == '>') {
        add_link_text(ip, "mailto:", p + b, e - b, p + b, e - b);
        *i = e + 1;
        return true;
    }
    return false;
}

// GFM bare autolinks: https://..., http://..., www....
static bool scan_bare_link(InlineParser* ip, u32* i) {
    const char* p = ip->p;
    const u32 s = *i;
    if (s > 0) {
        const char b = p[s - 1];
        if (!(md_is_space(b) || b == '(' || b == '*' || b == '_' || b == '~' || b == '"' || b == '\'')) return false;
    }
    const u32 rest = ip->len - s;
    u32 prefix = 0;
    if (rest > 8 && !memcmp(p + s, "https://", 8)) prefix = 8;
    else if (rest > 7 && !memcmp(p + s, "http://", 7)) prefix = 7;
    else if (rest > 4 && !memcmp(p + s, "www.", 4)) prefix = 4;
    if (!prefix) return false;
    u32 e = s + prefix;
    while (e < ip->len && !md_is_space(p[e]) && p[e] != '<') ++e;
    i64 bal = 0;    // '(' minus ')' in p[s..e), kept up to date while trimming (one pass: linear)
    for (u32 k = s; k < e; ++k) bal += p[k] == '(' ? 1 : p[k] == ')' ? -1 : 0;
    for (;;) {      // trailing punctuation and unbalanced ')' are not part of the link
        if (e <= s + prefix) return false;
        const char c = p[e - 1];
        if (strchr("?!.,:*_~'\";", c)) { --e; continue; }
        if (c == ')' && bal < 0) { --e; ++bal; continue; }
        break;
    }
    if (e <= s + prefix) return false;
    add_link_text(ip, prefix == 4 ? "https://" : "", p + s, e - s, p + s, e - s);
    *i = e;
    return true;
}

// "(dest "title")" after "]". Writes the unescaped destination to buf. Returns the index after ')' or 0.
static u32 scan_link_dest(InlineParser* ip, u32 i, u32* url, u32* url_len) {
    const char* p = ip->p;
    const u32 n = ip->len;
    if (i >= n || p[i] != '(') return 0;
    u32 k = i + 1;
    while (k < n && (p[k] == ' ' || p[k] == '\n')) ++k;
    u32 b = k, e = k;
    if (k < n && p[k] == '<') {
        b = ++k;
        while (k < n && p[k] != '>' && p[k] != '<' && p[k] != '\n') k += (p[k] == '\\' && k + 1 < n) ? 2 : 1;
        if (k >= n || p[k] != '>') return 0;
        e = k++;
    } else {
        u32 depth = 0;
        while (k < n && (u8)p[k] > ' ') {
            if (p[k] == '\\' && k + 1 < n && md_is_punct(p[k + 1])) { k += 2; continue; }
            if (p[k] == '(') { if (++depth > 32) return 0; }
            else if (p[k] == ')') { if (depth == 0) break; --depth; }
            ++k;
        }
        if (depth) return 0;
        e = k;
    }
    while (k < n && (p[k] == ' ' || p[k] == '\n')) ++k;
    if (k < n && (p[k] == '"' || p[k] == '\'' || p[k] == '(') && k > e) {
        const char close = p[k] == '(' ? ')' : p[k];
        const u32 title = ++k;
        while (k < n && p[k] != close && k - title <= MAX_TITLE) k += (p[k] == '\\' && k + 1 < n) ? 2 : 1;
        if (k >= n || p[k] != close) return 0;
        ++k;
        while (k < n && (p[k] == ' ' || p[k] == '\n')) ++k;
    }
    if (k >= n || p[k] != ')') return 0;
    *url = ip->d->buf.count;
    for (u32 j = b; j < e; ++j) {
        if (p[j] == '\\' && j + 1 < e && md_is_punct(p[j + 1])) ++j;
        if (!vec_push(&ip->d->buf, p[j])) { ip->ok = false; break; }
    }
    *url_len = ip->d->buf.count - *url;
    return k + 1;
}

static void pop_bracket(InlineParser* ip) {
    Vec<u32>* st = &ip->s->brackets;
    --st->count;
    if (ip->deactivated > st->count) ip->deactivated = st->count;
}

static void close_bracket(InlineParser* ip, u32* i) {
    Vec<u32>* st = &ip->s->brackets;
    if (!st->count) {
        put_text(ip, "]", 1);
        ++*i;
        return;
    }
    const u32 ot = st->data[st->count - 1];
    if (!tok(ip, (i32)ot)->active) {
        pop_bracket(ip);
        put_text(ip, "]", 1);
        ++*i;
        return;
    }
    u32 url = 0, url_len = 0;
    const u32 end = scan_link_dest(ip, *i + 1, &url, &url_len);
    pop_bracket(ip);
    if (!end) {
        put_text(ip, "]", 1);
        ++*i;
        return;
    }
    MdLink* lk = vec_push(&ip->d->links);
    if (!lk) { ip->ok = false; return; }
    lk->url = url;
    lk->url_len = url_len;
    process_emphasis(ip, tok(ip, (i32)ot)->delim_bottom);
    MdToken* o = tok(ip, (i32)ot);
    const bool image = o->bracket == 2;
    o->kind = T_LINK_OPEN;
    o->link = ip->d->links.count;
    o->len = 0;
    push_tok(ip, T_LINK_CLOSE);
    if (!image) {       // no links inside links: every "[" below goes inactive (each one only once)
        for (u32 k = ip->deactivated; k < st->count; ++k)
            if (tok(ip, (i32)st->data[k])->bracket == 1) tok(ip, (i32)st->data[k])->active = 0;
        ip->deactivated = st->count;
    }
    *i = end;
}

namespace {
struct Entity {
    const char* name;
    u32 cp;
};
}  // namespace

static const Entity ENTITIES[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
    { "copy", 0xA9 }, { "reg", 0xAE }, { "trade", 0x2122 }, { "hellip", 0x2026 }, { "mdash", 0x2014 },
    { "ndash", 0x2013 }, { "laquo", 0xAB }, { "raquo", 0xBB }, { "middot", 0xB7 }, { "times", 0xD7 },
    { "divide", 0xF7 }, { "deg", 0xB0 }, { "plusmn", 0xB1 }, { "rarr", 0x2192 }, { "larr", 0x2190 },
    { "uarr", 0x2191 }, { "darr", 0x2193 }, { "harr", 0x2194 }, { "le", 0x2264 }, { "ge", 0x2265 },
    { "ne", 0x2260 }, { "check", 0x2713 }, { "bull", 0x2022 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 },
    { "ldquo", 0x201C }, { "rdquo", 0x201D }, { "sect", 0xA7 }, { "para", 0xB6 }, { "euro", 0x20AC },
};

static bool scan_entity(InlineParser* ip, u32* i) {
    const char* p = ip->p;
    u32 k = *i + 1, cp = 0;
    if (k < ip->len && p[k] == '#') {
        ++k;
        const bool hex = k < ip->len && (p[k] | 0x20) == 'x';
        if (hex) ++k;
        const u32 b = k;
        while (k < ip->len && k - b < (hex ? 6u : 7u)) {
            const char c = p[k];
            if (c >= '0' && c <= '9') cp = cp * (hex ? 16 : 10) + (u32)(c - '0');
            else if (hex && (c | 0x20) >= 'a' && (c | 0x20) <= 'f') cp = cp * 16 + (u32)((c | 0x20) - 'a' + 10);
            else break;
            ++k;
        }
        if (k == b || k >= ip->len || p[k] != ';') return false;
        if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
    } else {
        const u32 b = k;
        while (k < ip->len && k - b < 8 && (((p[k] | 0x20) >= 'a' && (p[k] | 0x20) <= 'z'))) ++k;
        if (k == b || k >= ip->len || p[k] != ';') return false;
        for (const Entity& e : ENTITIES)
            if (strlen(e.name) == k - b && !memcmp(e.name, p + b, k - b)) cp = e.cp;
        if (!cp) return false;
    }
    char out[4];
    put_text(ip, out, utf8_encode(cp, out));
    *i = k + 1;
    return true;
}

static void newline(InlineParser* ip, u32* i) {
    Vec<MdToken>* v = &ip->s->tokens;
    u32 spaces = 0;
    if (v->count && v->data[v->count - 1].kind == T_TEXT && !v->data[v->count - 1].bracket) {
        MdToken* t = &v->data[v->count - 1];
        while (spaces < t->len && ip->d->buf.data[t->off + t->len - 1 - spaces] == ' ') ++spaces;
        t->len -= spaces;
        if (t->off + t->len + spaces == ip->d->buf.count) ip->d->buf.count -= spaces;
    }
    push_tok(ip, spaces >= 2 ? T_HARD : T_SOFT);
    ++*i;
    while (*i < ip->len && ip->p[*i] == ' ') ++*i;
}

// ---- flatten -------------------------------------------------------------------------------------------

static void emit(MdDoc* d, u32 first, u8 kind, u8 style, u32 off, u32 len, u32 link, bool* ok) {
    if (kind == MD_TEXT && !len) return;
    if (kind == MD_TEXT && d->spans.count > first) {
        MdSpan* l = &d->spans.data[d->spans.count - 1];
        if (l->kind == MD_TEXT && l->style == style && l->link == link && l->text + l->len == off) {
            l->len += len;
            return;
        }
    }
    MdSpan* s = vec_push(&d->spans);
    if (!s) { *ok = false; return; }
    s->kind = kind;
    s->style = style;
    s->text = off;
    s->len = len;
    s->link = link;
}

bool md_parse_inlines(MdDoc* d, MdScratch* s, u32 block, const char* src, u32 len) {
    InlineParser ip = { d, s, src, len, -1, -1, true, 0 };
    s->tokens.count = 0;
    s->brackets.count = 0;
    u8 code_fail[33] = {};
    u32 i = 0;
    while (i < len && ip.ok) {
        const char c = src[i];
        if (!is_special((u8)c)) {
            u32 j = i + 1;
            while (j < len && !is_special((u8)src[j])) ++j;
            put_text(&ip, src + i, j - i);
            i = j;
            continue;
        }
        switch (c) {
            case '\n': newline(&ip, &i); break;
            case '\\':
                if (i + 1 < len && md_is_punct(src[i + 1])) {
                    put_text(&ip, src + i + 1, 1);
                    i += 2;
                } else if (i + 1 < len && src[i + 1] == '\n') {
                    push_tok(&ip, T_HARD);
                    i += 2;
                    while (i < len && src[i] == ' ') ++i;
                } else {
                    put_text(&ip, "\\", 1);
                    ++i;
                }
                break;
            case '`': scan_code(&ip, &i, code_fail); break;
            case '*': case '_': case '~': scan_delims(&ip, &i); break;
            case '!':
                if (i + 1 < len && src[i + 1] == '[') {
                    if (MdToken* t = push_tok(&ip, T_TEXT)) {
                        t->bracket = 2;
                        t->active = 1;
                        t->len = 2;
                        t->delim_bottom = ip.dtail;
                        if (!vec_append(&d->buf, "![", 2)) ip.ok = false;
                        if (!vec_push(&s->brackets, s->tokens.count - 1)) ip.ok = false;
                    }
                    i += 2;
                } else {
                    put_text(&ip, "!", 1);
                    ++i;
                }
                break;
            case '[':
                if (MdToken* t = push_tok(&ip, T_TEXT)) {
                    t->bracket = 1;
                    t->active = 1;
                    t->len = 1;
                    t->delim_bottom = ip.dtail;
                    if (!vec_push(&d->buf, '[')) ip.ok = false;
                    if (!vec_push(&s->brackets, s->tokens.count - 1)) ip.ok = false;
                }
                ++i;
                break;
            case ']': close_bracket(&ip, &i); break;
            case '<':
                if (!scan_autolink(&ip, &i)) { put_text(&ip, "<", 1); ++i; }
                break;
            case '&':
                if (!scan_entity(&ip, &i)) { put_text(&ip, "&", 1); ++i; }
                break;
            default:    // 'h' / 'w': maybe a bare link (not inside link text)
                if (s->brackets.count || !scan_bare_link(&ip, &i)) { put_text(&ip, src + i, 1); ++i; }
                break;
        }
    }
    process_emphasis(&ip, -1);

    MdBlock* b = &d->blocks.data[block];
    b->span_first = d->spans.count;
    const u32 first = b->span_first;
    i32 em = 0, strong = 0, strike = 0;
    u32 link = 0;
    bool ok = ip.ok;
    for (u32 k = 0; k < s->tokens.count; ++k) {
        const MdToken* t = &s->tokens.data[k];
        auto style = [&]() { return (u8)((em > 0 ? MD_EM : 0) | (strong > 0 ? MD_STRONG : 0) | (strike > 0 ? MD_STRIKE : 0)); };
        switch (t->kind) {
            case T_TEXT: emit(d, first, MD_TEXT, style(), t->off, t->len, link, &ok); break;
            case T_CODE: emit(d, first, MD_TEXT, (u8)(style() | MD_CODE_SPAN), t->off, t->len, link, &ok); break;
            case T_DELIM:
                em -= t->closes[0];
                strong -= t->closes[1];
                strike -= t->closes[2];
                emit(d, first, MD_TEXT, style(), t->off, t->len, link, &ok);
                em += t->opens[0];
                strong += t->opens[1];
                strike += t->opens[2];
                break;
            case T_SOFT: emit(d, first, MD_SOFTBREAK, 0, 0, 0, 0, &ok); break;
            case T_HARD: emit(d, first, MD_HARDBREAK, 0, 0, 0, 0, &ok); break;
            case T_LINK_OPEN: link = t->link; break;
            case T_LINK_CLOSE: link = 0; break;
        }
    }
    b = &d->blocks.data[block];
    b->span_count = d->spans.count - b->span_first;
    return ok;
}
