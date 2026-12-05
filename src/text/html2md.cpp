// HTML → markdown (html2md.h): element stack with implicit closes, per-tag open / close handlers, scope selection
// (<main> / single <article>). Writing details live in html2md_out.cpp.
#include "core/json.h"
#include "core/str.h"
#include "text/html2md_internal.h"
#include <stdio.h>
#include <string.h>

namespace {

enum Tag : u8 {
    T_OTHER, T_BLOCK1, T_BLOCK2, T_H, T_A, T_IMG, T_BR, T_HR, T_UL, T_OL, T_LI, T_QUOTE, T_PRE, T_CODE, T_EM,
    T_STRONG, T_DEL, T_TABLE, T_TR, T_CELL, T_CAPTION, T_DL, T_DT, T_DD, T_TITLE, T_BASE, T_HEAD, T_DROP, T_MAIN,
    T_ARTICLE, T_P, T_BODY,
};

struct TagRow {
    const char* name;
    u8 tag;
};

constexpr TagRow TAGS[] = {
    { "a", T_A }, { "img", T_IMG }, { "br", T_BR }, { "hr", T_HR }, { "ul", T_UL }, { "ol", T_OL }, { "menu", T_UL },
    { "dir", T_UL }, { "li", T_LI }, { "blockquote", T_QUOTE }, { "pre", T_PRE }, { "xmp", T_DROP },
    { "listing", T_PRE }, { "code", T_CODE }, { "kbd", T_CODE }, { "samp", T_CODE }, { "tt", T_CODE },
    { "em", T_EM }, { "i", T_EM }, { "cite", T_EM }, { "var", T_EM }, { "dfn", T_EM }, { "strong", T_STRONG },
    { "b", T_STRONG }, { "del", T_DEL }, { "s", T_DEL }, { "strike", T_DEL }, { "table", T_TABLE }, { "tr", T_TR },
    { "td", T_CELL }, { "th", T_CELL }, { "caption", T_CAPTION }, { "dl", T_DL }, { "dt", T_DT }, { "dd", T_DD },
    { "title", T_TITLE }, { "base", T_BASE }, { "head", T_HEAD }, { "main", T_MAIN }, { "article", T_ARTICLE },
    { "p", T_P }, { "body", T_BODY }, { "h1", T_H }, { "h2", T_H }, { "h3", T_H }, { "h4", T_H }, { "h5", T_H },
    { "h6", T_H },
    { "div", T_BLOCK1 }, { "section", T_BLOCK2 }, { "header", T_BLOCK1 }, { "aside", T_BLOCK1 },
    { "address", T_BLOCK1 }, { "center", T_BLOCK1 }, { "dialog", T_BLOCK1 }, { "fieldset", T_BLOCK1 },
    { "figcaption", T_BLOCK1 }, { "form", T_BLOCK1 }, { "hgroup", T_BLOCK1 }, { "legend", T_BLOCK1 },
    { "summary", T_BLOCK1 }, { "tbody", T_OTHER }, { "figure", T_BLOCK2 }, { "details", T_BLOCK2 },
    { "script", T_DROP }, { "style", T_DROP }, { "noscript", T_DROP }, { "svg", T_DROP }, { "math", T_DROP },
    { "template", T_DROP }, { "iframe", T_DROP }, { "object", T_DROP }, { "embed", T_DROP }, { "canvas", T_DROP },
    { "select", T_DROP }, { "button", T_DROP }, { "textarea", T_DROP }, { "input", T_DROP }, { "nav", T_DROP },
    { "footer", T_DROP }, { "audio", T_DROP }, { "video", T_DROP }, { "map", T_DROP }, { "noembed", T_DROP },
    { "noframes", T_DROP }, { "datalist", T_DROP }, { "meter", T_DROP }, { "progress", T_DROP }, { "rp", T_DROP },
    { "rt", T_DROP },
};

// Element names are interned for the stack lookups: 1 + row of TAGS, ID_OPTION, or 0 for any other name.
static_assert(ARRAY_COUNT(TAGS) + 2 <= 256, "ids are u8");
constexpr u8 ID_OPTION = (u8)(ARRAY_COUNT(TAGS) + 1);
constexpr u32 KNOWN_IDS = ID_OPTION + 1u;

constexpr bool name_eq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

constexpr u8 name_id(const char* nm) {
    for (u32 i = 0; i < ARRAY_COUNT(TAGS); ++i)
        if (name_eq(TAGS[i].name, nm)) return (u8)(i + 1);
    return name_eq(nm, "option") ? ID_OPTION : (u8)0;
}

constexpr u8 ID_A = name_id("a"), ID_LI = name_id("li"), ID_UL = name_id("ul"), ID_OL = name_id("ol"),
             ID_MENU = name_id("menu"), ID_DIR = name_id("dir"), ID_TABLE = name_id("table"), ID_DT = name_id("dt"),
             ID_DD = name_id("dd"), ID_DL = name_id("dl"), ID_TR = name_id("tr"), ID_TD = name_id("td"),
             ID_TH = name_id("th"), ID_HEAD = name_id("head");

// Open elements are chained per name (known ids) or per hash bucket of the name (others), so finding the nearest
// open element of a name doesn't walk the whole stack for every tag of a tag soup.
constexpr u32 NAME_BUCKETS = 256;
constexpr u32 CHAINS = KNOWN_IDS + NAME_BUCKETS;
// Elements of a bucket looked at for an end tag of an unknown name: only misnested soup with that many open
// elements of colliding names above the match loses the match.
constexpr u32 BUCKET_WALK_MAX = 32;

const char* const VOID_TAGS[] = { "area", "base", "br", "col", "embed", "hr", "img", "input", "keygen", "link", "meta",
                                  "param", "source", "track", "wbr" };
const char* const HEAD_CHILDREN[] = { "title", "meta", "link", "script", "style", "base", "noscript", "template" };

enum ElemFlags : u16 {
    E_ACTIVE = 1, E_SKIP = 2, E_SCOPE = 4, E_LEVEL = 8, E_LINK = 16, E_FRAG = 32, E_HEADING = 64, E_QUOTE = 128,
    E_PRE = 256, E_CODE = 512, E_EMPH = 1024, E_TABLE = 2048, E_CELL = 4096,
};

struct Elem {
    char name[12];
    u8 tag, level;
    u16 flags;
    u16 chain;                  // Conv.chain_top index
    u16 below;                  // next lower element of the same chain (stack index + 1), 0 = none
    u32 mark, serial;
    u32 aux, aux_len;           // link: raw href in Conv.hrefs; emphasis: marker kind
};

enum Scope : u8 { SCOPE_PAGE, SCOPE_MAIN, SCOPE_ARTICLE };

struct Conv {
    H2m w;
    Elem stack[HTML_MAX_DEPTH];
    u32 depth;
    u16 chain_top[CHAINS];      // topmost element of each chain (stack index + 1), 0 = none
    u32 skip_count, in_scope;
    u8 scope;
    bool scope_done;
    Vec<char> base;             // page URL, replaced by <base href>
    bool base_set;
    Vec<char> hrefs;
    Vec<char> title;
    bool title_capture, title_done;
};

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

bool attr_is(const HtmlTok* t, const char* name, const char* lower_value) {
    u32 n;
    const char* v = html_attr(t, name, &n);
    return v && html_name_is(v, n, lower_value);
}

// hidden, aria-hidden="true", role=navigation / contentinfo, style="display: none".
bool is_hidden(const HtmlTok* t) {
    if (html_attr(t, "hidden", nullptr) || attr_is(t, "aria-hidden", "true") || attr_is(t, "role", "navigation") ||
        attr_is(t, "role", "contentinfo"))
        return true;
    u32 n;
    const char* st = html_attr(t, "style", &n);
    if (!st) return false;
    char flat[256];
    u32 k = 0;
    for (u32 i = 0; i < n && k + 1 < sizeof(flat); ++i)
        if (st[i] != ' ' && st[i] != '\t') flat[k++] = lower(st[i]);
    flat[k] = 0;
    return strstr(flat, "display:none") != nullptr;
}

}  // namespace

static void lower_name(const HtmlTok* t, char* out, u32 cap) {
    u32 n = t->len < cap - 1 ? t->len : cap - 1;
    for (u32 i = 0; i < n; ++i) out[i] = lower(t->text[i]);
    out[n] = 0;
}

static u32 chain_of(const char* nm, u8 id) {
    if (id) return id;
    u32 h = 2166136261u;
    for (const char* p = nm; *p; ++p) h = (h ^ (u8)*p) * 16777619u;
    return KNOWN_IDS + (h >> 8) % NAME_BUCKETS;
}

static bool in_list(const char* nm, const char* const* list, u32 n) {
    for (u32 i = 0; i < n; ++i)
        if (!strcmp(list[i], nm)) return true;
    return false;
}

static bool emit_ok(const Conv* c) { return !c->skip_count && (c->scope == SCOPE_PAGE || c->in_scope); }

static const char* base_url(const Conv* c) { return c->base.count ? c->base.data : nullptr; }

static void lang_from_class(H2m* w, const HtmlTok* t) {
    u32 n;
    const char* cls = html_attr(t, "class", &n);
    if (!cls || w->pre_lang[0]) return;
    for (u32 i = 0; i < n;) {
        while (i < n && cls[i] == ' ') ++i;
        u32 e = i;
        while (e < n && cls[e] != ' ') ++e;
        const char* word = cls + i;
        u32 len = e - i, skip = 0;
        if (len > 9 && !memcmp(word, "language-", 9)) skip = 9;
        else if (len > 5 && !memcmp(word, "lang-", 5)) skip = 5;
        if (skip) {
            u32 k = 0;
            for (u32 j = skip; j < len && k + 1 < sizeof(w->pre_lang); ++j) {
                const char ch = word[j];
                if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '#' || ch == '_')
                    w->pre_lang[k++] = ch;
            }
            w->pre_lang[k] = 0;
            return;
        }
        i = e;
    }
}

// ---- open / close handlers (only for elements opened while output is on) ----

static void emph_open(Conv* c, Elem* e, u32* counter, u8 kind) {
    H2m* w = &c->w;
    if (*counter || w->in_code || w->pre_depth) return;
    ++*counter;
    static const char* const MARKS[] = { "*", "**", "~~" };
    h2m_begin(w);
    h2m_puts(w, MARKS[kind]);
    e->mark = h2m_target(w)->count;
    e->serial = w->serial;
    e->aux = kind;
    e->flags |= E_EMPH;
    w->glue = true;
}

static void emph_close(Conv* c, Elem* e) {
    H2m* w = &c->w;
    static const char* const MARKS[] = { "*", "**", "~~" };
    u32* counters[] = { &w->in_em, &w->in_strong, &w->in_del };
    --*counters[e->aux];
    if (e->serial != w->serial) return;
    Vec<char>* t = h2m_target(w);
    const u32 n = (u32)strlen(MARKS[e->aux]);
    if (t->count == e->mark && t->count >= n) t->count -= n;
    else h2m_puts(w, MARKS[e->aux]);
}

static void link_open(Conv* c, Elem* e, const HtmlTok* t) {
    H2m* w = &c->w;
    u32 n;
    const char* href = html_attr(t, "href", &n);
    if (w->in_link || !href) return;
    while (n && (*href == ' ' || *href == '\n' || *href == '\t')) { ++href; --n; }
    if (!n || (n >= 11 && html_name_is(href, 11, "javascript:"))) return;
    if (href[0] == '#') {       // in-page anchor: text only (permalink symbols dropped on close)
        e->mark = h2m_target(w)->count;
        e->serial = w->serial;
        e->flags |= E_FRAG;
        return;
    }
    h2m_begin(w);
    h2m_puts(w, "[");
    e->mark = h2m_target(w)->count;
    e->serial = w->serial;
    e->aux = c->hrefs.count;
    e->aux_len = n;
    buf_append(&c->hrefs, href, n);
    e->flags |= E_LINK;
    ++w->in_link;
    w->glue = true;
}

static void link_close(Conv* c, Elem* e) {
    H2m* w = &c->w;
    Vec<char>* t = h2m_target(w);
    if (e->flags & E_FRAG) {
        if (e->serial != w->serial || t->count < e->mark) return;
        const u32 len = t->count - e->mark;
        bool alnum = false;
        for (u32 i = e->mark; i < t->count; ++i) {
            const char ch = t->data[i];
            alnum = alnum || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
        }
        if (!alnum && len <= 4) t->count = e->mark;
        return;
    }
    --w->in_link;
    if (e->serial != w->serial) return;
    if (t->count == e->mark) {
        if (t->count) --t->count;     // empty link text: drop the '['
        return;
    }
    h2m_puts(w, "](");
    h2m_url(w, base_url(c), c->hrefs.data + e->aux, e->aux_len);
    h2m_puts(w, ")");
}

static void image(Conv* c, const HtmlTok* t) {
    H2m* w = &c->w;
    u32 n, an = 0;
    const char* src = html_attr(t, "src", &n);
    if (!src || !n || (n >= 5 && html_name_is(src, 5, "data:"))) return;
    if (attr_is(t, "width", "1") || attr_is(t, "height", "1") || attr_is(t, "width", "0") || attr_is(t, "height", "0")) return;
    const char* alt = html_attr(t, "alt", &an);
    h2m_begin(w);
    h2m_puts(w, "![");
    if (alt) {
        Vec<char> d = {};
        html_decode_append(&d, alt, an);
        bool sp = false, any = false;
        for (u32 i = 0; i < d.count; ++i) {
            const char ch = d.data[i];
            if (ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r') { sp = any; continue; }
            if (ch == '[' || ch == ']' || ch == '|') continue;
            if (sp) h2m_write(w, " ", 1);
            h2m_write(w, &ch, 1);
            sp = false;
            any = true;
        }
        vec_free(&d);
    }
    h2m_puts(w, "](");
    h2m_url(w, base_url(c), src, n);
    h2m_puts(w, ")");
}

static void open_elem(Conv* c, Elem* e, const HtmlTok* t) {
    H2m* w = &c->w;
    if (w->pre_depth && e->tag != T_BR && e->tag != T_CODE && e->tag != T_PRE) return;    // markup inside <pre> is ignored
    switch (e->tag) {
    case T_BLOCK1: h2m_break(w, 1); break;
    case T_BLOCK2: case T_P: case T_DL: case T_MAIN: case T_ARTICLE: h2m_break(w, 2); break;
    case T_H:
        h2m_break(w, 2);
        if (!h2m_inline_only(w)) {
            u32 k = 0;
            for (; k < e->level && k < 6; ++k) w->prefix[k] = '#';
            w->prefix[k++] = ' ';
            w->prefix[k] = 0;
        }
        ++w->in_heading;
        e->flags |= E_HEADING;
        break;
    case T_A: link_open(c, e, t); break;
    case T_IMG: image(c, t); break;
    case T_BR: h2m_br(w); break;
    case T_HR:
        if (h2m_inline_only(w)) { w->space = true; break; }
        h2m_break(w, 2);
        h2m_begin(w);
        h2m_puts(w, "---");
        h2m_break(w, 2);
        break;
    case T_UL: case T_OL:
        if (h2m_inline_only(w)) { w->space = true; break; }
        h2m_break(w, w->list_depth ? 1 : 2);
        if (w->list_depth < H2M_MAX_LISTS) {
            H2mList* l = &w->lists[w->list_depth++];
            l->ordered = e->tag == T_OL;
            u32 sn;
            const char* start = l->ordered ? html_attr(t, "start", &sn) : nullptr;
            l->next = 1;
            if (start && sn && sn < 9) {
                char num[12];
                memcpy(num, start, sn);
                num[sn] = 0;
                const long v = strtol(num, nullptr, 10);
                if (v >= 0 && v < 100000000) l->next = (u32)v;
            }
            l->indent = l->ordered ? 3 : 2;
            e->flags |= E_LEVEL;
        }
        break;
    case T_LI:
        if (h2m_inline_only(w)) { w->space = true; break; }
        h2m_break(w, 1);
        if (w->list_depth && w->lists[w->list_depth - 1].ordered) {
            H2mList* l = &w->lists[w->list_depth - 1];
            snprintf(w->marker, sizeof(w->marker), "%u. ", l->next++);
            l->indent = (u32)strlen(w->marker);
        } else {
            str_copy(w->marker, sizeof(w->marker), "- ");
            if (w->list_depth) w->lists[w->list_depth - 1].indent = 2;
        }
        break;
    case T_QUOTE:
        if (h2m_inline_only(w)) { w->space = true; break; }
        h2m_break(w, 2);
        ++w->quote;
        e->flags |= E_QUOTE;
        break;
    case T_PRE:
        if (w->pre_depth) break;
        if (h2m_inline_only(w)) {
            e->tag = T_CODE;
            open_elem(c, e, t);
            break;
        }
        h2m_break(w, 2);
        ++w->pre_depth;
        w->pre_lang[0] = 0;
        lang_from_class(w, t);
        e->flags |= E_PRE;
        break;
    case T_CODE:
        if (w->pre_depth) { lang_from_class(w, t); break; }
        if (w->in_code) break;
        h2m_begin(w);
        e->mark = h2m_target(w)->count;
        e->serial = w->serial;
        ++w->in_code;
        e->flags |= E_CODE;
        w->glue = true;
        break;
    case T_EM: emph_open(c, e, &w->in_em, 0); break;
    case T_STRONG: emph_open(c, e, &w->in_strong, 1); break;
    case T_DEL: emph_open(c, e, &w->in_del, 2); break;
    case T_DT: h2m_break(w, 1); emph_open(c, e, &w->in_strong, 1); break;
    case T_DD:
        h2m_break(w, 1);
        if (!h2m_inline_only(w)) str_copy(w->prefix, sizeof(w->prefix), ": ");
        break;
    case T_TABLE:
        if (!w->table_depth && !w->in_heading && !w->in_link) h2m_break(w, 2);
        else w->space = true;
        if (w->table_depth == 0) {
            w->tbl.text.count = w->tbl.cells.count = w->tbl.row_first.count = 0;
            w->tbl.in_cell = w->tbl.caption = false;
            w->tbl.caption_len = 0;
        }
        ++w->table_depth;
        e->flags |= E_TABLE;
        break;
    case T_TR:
        if (w->table_depth == 1) {
            h2m_table_cell_end(w);
            h2m_table_row(w);
        } else {
            w->space = true;
        }
        break;
    case T_CELL:
        if (w->table_depth == 1) {
            h2m_table_cell_end(w);
            u32 cn;
            const char* cs = html_attr(t, "colspan", &cn);
            u32 span = 1;
            if (cs && cn && cn < 4) {
                char num[8];
                memcpy(num, cs, cn);
                num[cn] = 0;
                const long v = strtol(num, nullptr, 10);
                if (v > 1 && v <= (long)H2M_MAX_COLS) span = (u32)v;
            }
            h2m_table_cell_begin(w, span);
            e->flags |= E_CELL;
        } else {
            w->space = true;
        }
        break;
    case T_CAPTION:
        if (w->table_depth == 1 && !w->tbl.in_cell) {
            w->tbl.caption = true;
            w->tbl.caption_start = w->tbl.text.count;
            w->tbl.in_cell = true;
            ++w->serial;
            w->glue = true;
            e->flags |= E_CELL;
        }
        break;
    default: break;
    }
}

static void close_elem(Conv* c, Elem* e) {
    H2m* w = &c->w;
    if (e->tag == T_TITLE && c->title_capture) {
        c->title_capture = false;
        c->title_done = true;
        u32 n = c->title.count;
        while (n && c->title.data[n - 1] == ' ') --n;
        if (n && !w->out->count) {
            h2m_puts(w, "# ");
            h2m_write(w, c->title.data, n);
            w->at_bol = false;
            h2m_break(w, 2);
        }
    }
    if (e->flags & E_SKIP) --c->skip_count;
    if (e->flags & E_SCOPE) {
        --c->in_scope;
        c->scope_done = true;
    }
    if (!(e->flags & E_ACTIVE)) return;
    if (e->flags & E_EMPH) emph_close(c, e);
    if (e->flags & (E_LINK | E_FRAG)) link_close(c, e);
    if (e->flags & E_CODE) {
        --w->in_code;
        if (e->serial == w->serial) h2m_code_close(w, e->mark);
    }
    if (e->flags & E_PRE) {
        if (!--w->pre_depth) h2m_pre_flush(w);
    }
    if (e->flags & E_CELL) h2m_table_cell_end(w);
    if (e->flags & E_TABLE) {
        if (!--w->table_depth) {
            h2m_table_cell_end(w);
            h2m_table_flush(w);
        }
    }
    if (e->flags & E_HEADING) {
        --w->in_heading;
        w->prefix[0] = 0;
    }
    if (e->flags & E_QUOTE) --w->quote;
    if (e->flags & E_LEVEL) --w->list_depth;
    switch (e->tag) {
    case T_BLOCK1: case T_LI: case T_DT: h2m_break(w, 1); break;
    case T_DD: w->prefix[0] = 0; h2m_break(w, 1); break;
    case T_BLOCK2: case T_P: case T_DL: case T_H: case T_QUOTE: case T_MAIN: case T_ARTICLE: h2m_break(w, 2); break;
    case T_UL: case T_OL: if (e->flags & E_LEVEL) h2m_break(w, w->list_depth ? 1 : 2); break;
    default: break;
    }
    if (e->tag == T_LI) w->marker[0] = 0;
}

static void push_elem(Conv* c, const Elem* e) {
    Elem* s = &c->stack[c->depth++];
    *s = *e;
    s->below = c->chain_top[s->chain];
    c->chain_top[s->chain] = (u16)c->depth;
}

static void pop_to(Conv* c, u32 index) {
    while (c->depth > index) {
        Elem* e = &c->stack[--c->depth];
        c->chain_top[e->chain] = e->below;
        close_elem(c, e);
    }
}

// Index of the nearest open element with name id `id` above any element named in `stop`, or ~0u.
static u32 find_open(const Conv* c, u8 id, const u8* stop = nullptr, u32 nstop = 0) {
    const u32 top = c->chain_top[id];
    if (!top) return ~0u;
    for (u32 k = 0; k < nstop; ++k)
        if (c->chain_top[stop[k]] > top) return ~0u;
    return top - 1;
}

// Same for any name (an end tag).
static u32 find_open_name(const Conv* c, const char* nm) {
    const u8 id = name_id(nm);
    if (id) return find_open(c, id);
    u32 seen = 0;
    for (u32 i = c->chain_top[chain_of(nm, 0)]; i && seen < BUCKET_WALK_MAX; i = c->stack[i - 1].below, ++seen)
        if (!strcmp(c->stack[i - 1].name, nm)) return i - 1;
    return ~0u;
}

static void implicit_close(Conv* c, u8 id, u8 tag) {
    static const u8 LIST_STOP[] = { ID_UL, ID_OL, ID_MENU, ID_DIR, ID_TABLE };
    static const u8 DL_STOP[] = { ID_DL, ID_TABLE };
    static const u8 ROW_STOP[] = { ID_TABLE };
    static const u8 CELL_STOP[] = { ID_TR, ID_TABLE };
    u32 i = ~0u;
    if (tag == T_LI) i = find_open(c, ID_LI, LIST_STOP, ARRAY_COUNT(LIST_STOP));
    else if (tag == T_DT || tag == T_DD) {
        i = find_open(c, ID_DT, DL_STOP, ARRAY_COUNT(DL_STOP));
        const u32 j = find_open(c, ID_DD, DL_STOP, ARRAY_COUNT(DL_STOP));
        if (j != ~0u && (i == ~0u || j > i)) i = j;
    } else if (tag == T_TR) i = find_open(c, ID_TR, ROW_STOP, ARRAY_COUNT(ROW_STOP));
    else if (tag == T_CELL) {
        i = find_open(c, ID_TD, CELL_STOP, ARRAY_COUNT(CELL_STOP));
        const u32 j = find_open(c, ID_TH, CELL_STOP, ARRAY_COUNT(CELL_STOP));
        if (j != ~0u && (i == ~0u || j > i)) i = j;
    } else if (tag == T_A) i = find_open(c, ID_A);
    else if (id == ID_OPTION) i = find_open(c, ID_OPTION);
    if (i != ~0u) pop_to(c, i);
    const bool block = tag == T_P || tag == T_BLOCK1 || tag == T_BLOCK2 || tag == T_H || tag == T_UL || tag == T_OL ||
                       tag == T_PRE || tag == T_QUOTE || tag == T_TABLE || tag == T_HR || tag == T_DL || tag == T_MAIN ||
                       tag == T_ARTICLE;
    if (block && c->depth && c->stack[c->depth - 1].tag == T_P) pop_to(c, c->depth - 1);
}

static void on_start(Conv* c, const HtmlTok* t) {
    char nm[12];
    lower_name(t, nm, sizeof(nm));
    const u8 id = name_id(nm);
    const u8 tag = id && id <= ARRAY_COUNT(TAGS) ? TAGS[id - 1].tag : (u8)T_OTHER;
    // A body element while <head> is still open ends the head.
    if (c->skip_count && !in_list(nm, HEAD_CHILDREN, ARRAY_COUNT(HEAD_CHILDREN))) {
        const u32 h = find_open(c, ID_HEAD);
        if (h != ~0u) pop_to(c, h);
    }
    if (tag == T_BASE) {
        u32 n;
        const char* href = html_attr(t, "href", &n);
        if (href && n && !c->base_set) {
            Vec<char> b = {};
            html_resolve_url(base_url(c), href, n, &b);
            c->base.count = 0;
            buf_append(&c->base, b.data, b.count);
            vec_push(&c->base, '\0');
            --c->base.count;
            vec_free(&b);
            c->base_set = true;
        }
        return;
    }
    implicit_close(c, id, tag);
    const bool is_void = in_list(nm, VOID_TAGS, ARRAY_COUNT(VOID_TAGS));
    if (!is_void && c->depth == HTML_MAX_DEPTH) return;     // too deep: inert
    Elem e = {};
    str_copy(e.name, sizeof(e.name), nm);
    e.tag = tag;
    e.chain = (u16)chain_of(nm, id);
    if (tag == T_H) e.level = (u8)(nm[1] - '0');
    if (tag == T_TITLE && !c->title_done && !c->title_capture) {
        const bool in_head = find_open(c, ID_HEAD) != ~0u;
        if (c->skip_count == (in_head ? 1u : 0u)) {
            c->title_capture = true;
            c->title.count = 0;
        }
    }
    const bool drop = tag == T_DROP || tag == T_HEAD || is_hidden(t);
    if (drop) e.flags |= E_SKIP;
    if (c->scope != SCOPE_PAGE && !c->scope_done && !c->in_scope &&
        ((c->scope == SCOPE_MAIN && (tag == T_MAIN || attr_is(t, "role", "main"))) || (c->scope == SCOPE_ARTICLE && tag == T_ARTICLE))) {
        e.flags |= E_SCOPE;
        ++c->in_scope;
    }
    if (!drop && emit_ok(c)) {
        e.flags |= E_ACTIVE;
        open_elem(c, &e, t);
    }
    if (drop) ++c->skip_count;
    if (is_void) {
        if (drop) --c->skip_count;
        if (e.flags & E_SCOPE) --c->in_scope;
        return;
    }
    push_elem(c, &e);
}

static void on_end(Conv* c, const HtmlTok* t) {
    char nm[12];
    lower_name(t, nm, sizeof(nm));
    if (in_list(nm, VOID_TAGS, ARRAY_COUNT(VOID_TAGS))) return;
    const u32 i = find_open_name(c, nm);
    if (i != ~0u) pop_to(c, i);
}

static void on_text(Conv* c, const HtmlTok* t) {
    if (c->title_capture) {
        Vec<char> d = {};
        html_decode_append(&d, t->text, t->len);
        for (u32 i = 0; i < d.count && c->title.count < 1024; ++i) {
            char ch = d.data[i];
            if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
            if (ch == ' ' && (!c->title.count || c->title.data[c->title.count - 1] == ' ')) continue;
            vec_push(&c->title, ch);
        }
        vec_free(&d);
        return;
    }
    if (!emit_ok(c)) return;
    H2m* w = &c->w;
    if (w->table_depth && !w->tbl.in_cell) return;     // whitespace between table tags
    h2m_text(w, t->text, t->len);
}

static u8 detect_scope(const char* html, u32 len) {
    HtmlLexer lx;
    html_lex_init(&lx, html, len);
    HtmlTok* t = (HtmlTok*)malloc(sizeof(HtmlTok));
    if (!t) return SCOPE_PAGE;
    u32 mains = 0, articles = 0;
    while (html_lex_next(&lx, t)) {
        if (t->kind != HTOK_START) continue;
        if (html_name_is(t->text, t->len, "main") || attr_is(t, "role", "main")) ++mains;
        else if (html_name_is(t->text, t->len, "article")) ++articles;
    }
    free(t);
    if (mains) return SCOPE_MAIN;
    return articles == 1 ? SCOPE_ARTICLE : SCOPE_PAGE;
}

static void finish(Conv* c) {
    Vec<char>* out = c->w.out;
    u32 n = out->count;
    if (c->w.full) {
        while (n && out->data[n - 1] != '\n') --n;
    }
    while (n && (out->data[n - 1] == '\n' || out->data[n - 1] == ' ')) --n;
    out->count = n;
    if (c->w.full) buf_append(out, "\n\n[... output truncated]", 24);
    vec_push(out, '\0');
    --out->count;
}

bool html_to_markdown(const char* html, u32 len, const Html2MdOpts* opts, Vec<char>* out) {
    Conv* c = (Conv*)calloc(1, sizeof(Conv));
    HtmlTok* t = (HtmlTok*)malloc(sizeof(HtmlTok));
    if (!c || !t) {
        free(c);
        free(t);
        return false;
    }
    out->count = 0;
    c->w.out = out;
    c->w.max_out = opts && opts->max_out ? opts->max_out : 8u * 1024 * 1024;
    c->w.at_bol = true;
    if (opts && opts->base_url && opts->base_url[0]) {
        buf_append(&c->base, opts->base_url, (u32)strlen(opts->base_url));
        vec_push(&c->base, '\0');
        --c->base.count;
    }
    c->scope = opts && opts->whole_page ? (u8)SCOPE_PAGE : detect_scope(html, len);
    HtmlLexer lx;
    html_lex_init(&lx, html, len);
    while (!c->w.full && html_lex_next(&lx, t)) {
        if (t->kind == HTOK_START) on_start(c, t);
        else if (t->kind == HTOK_END) on_end(c, t);
        else if (t->kind == HTOK_TEXT) on_text(c, t);
    }
    pop_to(c, 0);
    finish(c);
    vec_free(&c->w.pre);
    vec_free(&c->w.tbl.text);
    vec_free(&c->w.tbl.cells);
    vec_free(&c->w.tbl.row_first);
    vec_free(&c->base);
    vec_free(&c->hrefs);
    vec_free(&c->title);
    free(t);
    free(c);
    return true;
}
