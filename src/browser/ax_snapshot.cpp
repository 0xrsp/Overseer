// Accessibility.getFullAXTree → compact text (ax_snapshot.h).
#include "browser/ax_snapshot.h"
#include "core/json.h"
#include <stdio.h>
#include <string.h>

namespace {
struct AxNode {
    u32 json;               // the node object in the JsonDoc
    const char* id;
    const char* role;
    const char* name;
    u32 children;           // first element of childIds (JSON_NONE when none)
    u32 child_count;
    u64 backend;
    bool ignored;
    bool has_parent;        // parentId given and found
    bool visited;
};
struct Frame {
    u32 node;               // index into nodes
    u32 next_child;         // next element of its childIds array
    u32 depth;              // indentation of its children
    const char* name;       // nearest emitted ancestor name / value (text repeating them is redundant)
    const char* value;
};
struct Builder {
    const JsonDoc* d;
    Vec<AxNode> nodes;
    Vec<u32> table;         // open addressing: index + 1, 0 = empty
    Vec<char>* out;
    const AxSnapshotOptions* opt;
    AxSnapshotStats st;
    u32 start;              // out->count at entry
    u64 search_budget;      // byte comparisons left for redundant-text checks (page text is untrusted)
};
constexpr u32 MAX_STACK = 4096;
constexpr u64 SEARCH_BUDGET = 16u * 1024 * 1024;
}  // namespace

static u64 hash_str(const char* s) {
    u64 h = 14695981039346656037ull;
    for (; *s; ++s) h = (h ^ (u8)*s) * 1099511628211ull;
    return h;
}

static bool table_build(Builder* b) {
    u32 cap = 16;
    while (cap < b->nodes.count * 2) cap *= 2;
    if (!vec_reserve(&b->table, cap)) return false;
    memset(b->table.data, 0, cap * sizeof(u32));
    b->table.count = cap;
    for (u32 i = 0; i < b->nodes.count; ++i) {
        u32 h = (u32)hash_str(b->nodes.data[i].id) & (cap - 1);
        while (b->table.data[h]) h = (h + 1) & (cap - 1);
        b->table.data[h] = i + 1;
    }
    return true;
}

static u32 table_find(const Builder* b, const char* id) {
    const u32 cap = b->table.count;
    u32 h = (u32)hash_str(id) & (cap - 1);
    for (u32 k = 0; k < cap && b->table.data[h]; ++k, h = (h + 1) & (cap - 1)) {
        const u32 i = b->table.data[h] - 1;
        if (!strcmp(b->nodes.data[i].id, id)) return i;
    }
    return ~0u;
}

// "value" of an AXValue object ({"type":..,"value":..}): string or number text; "" otherwise.
static const char* ax_value_str(const JsonDoc* d, u32 obj) {
    if (json_kind(d, obj) != JSON_OBJECT) return "";
    const u32 v = json_get(d, obj, "value");
    const u8 k = json_kind(d, v);
    return k == JSON_STRING || k == JSON_NUMBER ? json_str(d, v) : "";
}

static bool over_budget(const Builder* b) { return b->out->count - b->start >= b->opt->max_bytes; }

static void put(Builder* b, const char* s, u32 n) { buf_append(b->out, s, n); }
static void puts_(Builder* b, const char* s) { put(b, s, (u32)strlen(s)); }

// Text on one line: newlines / tabs → escapes, quotes escaped when quoted, cut at max_text code points.
static void put_text(Builder* b, const char* s, bool quoted) {
    u32 cps = 0;
    if (quoted) put(b, "\"", 1);
    for (const char* p = s; *p; ++p) {
        if (((u8)*p & 0xC0) != 0x80 && ++cps > b->opt->max_text) { puts_(b, "\xE2\x80\xA6"); break; }
        const char c = *p;
        if (c == '\n') puts_(b, "\\n");
        else if (c == '\r') {}
        else if (c == '\t') put(b, " ", 1);
        else if (c == '"' && quoted) puts_(b, "\\\"");
        else if (c == '\\' && quoted) puts_(b, "\\\\");
        else put(b, &c, 1);
    }
    if (quoted) put(b, "\"", 1);
}

// strstr(hay, needle) != null within the snapshot's comparison budget: a page can make both strings long
// ("aaa…a" / "aaa…ab"), and a naive search per text node would then be quadratic. Out of budget: false (the text
// is listed, the output budget still bounds it).
static bool contains(Builder* b, const char* hay, const char* needle) {
    for (const char* h = hay; *h && b->search_budget; ++h) {
        u64 k = 0;
        while (needle[k] && h[k] == needle[k] && k < b->search_budget) ++k;
        if (!needle[k]) return true;
        b->search_budget -= k < b->search_budget ? k + 1 : b->search_budget;
    }
    return false;
}

static bool is_blank(const char* s) {
    for (; *s; ++s)
        if (*s != ' ' && *s != '\n' && *s != '\t' && *s != '\r') return false;
    return true;
}

static bool role_in(const char* role, const char* const* list, u32 n) {
    for (u32 i = 0; i < n; ++i)
        if (!strcmp(role, list[i])) return true;
    return false;
}

// Roles that mean something even without a name or children.
static bool role_is_control(const char* role) {
    static const char* const k[] = { "button", "link", "textbox", "searchbox", "checkbox", "radio", "combobox", "listbox",
                                     "slider", "spinbutton", "switch", "tab", "menuitem", "menuitemcheckbox", "menuitemradio",
                                     "option", "img", "image", "separator", "progressbar", "meter", "scrollbar", "treeitem",
                                     "Iframe", "iframe", "canvas", "video", "audio" };
    return role_in(role, k, ARRAY_COUNT(k));
}

static const char* node_value(const Builder* b, const AxNode* n) { return ax_value_str(b->d, json_get(b->d, n->json, "value")); }

// Subtrees never shown (list bullets, text runs).
static bool role_pruned(const char* role) { return !strcmp(role, "InlineTextBox") || !strcmp(role, "ListMarker"); }

// The only meaningful child of `n` when it is visible static text, else null.
static AxNode* single_text_child(Builder* b, const AxNode* n) {
    AxNode* text = nullptr;
    for (u32 e = n->children; e != JSON_NONE; e = json_node(b->d, e)->next) {
        const u32 ci = table_find(b, json_str(b->d, e));
        if (ci == ~0u) continue;
        AxNode* c = &b->nodes.data[ci];
        if (c->visited || role_pruned(c->role) || (c->ignored && !c->child_count)) continue;
        if (text || c->ignored || strcmp(c->role, "StaticText") != 0 || is_blank(c->name) || c->child_count > 1) return nullptr;
        text = c;
    }
    return text;
}

static void put_states(Builder* b, const AxNode* n) {
    const JsonDoc* d = b->d;
    const u32 props = json_get(d, n->json, "properties");
    if (json_kind(d, props) != JSON_ARRAY) return;
    for (u32 p = json_node(d, props)->first; p != JSON_NONE; p = json_node(d, p)->next) {
        const char* pname = json_str(d, json_get(d, p, "name"));
        const u32 val = json_get(d, json_get(d, p, "value"), "value");
        const u8 k = json_kind(d, val);
        const bool t = k == JSON_TRUE, f = k == JSON_FALSE;
        const char* sv = k == JSON_STRING || k == JSON_NUMBER ? json_str(d, val) : "";
        char tmp[64];
        tmp[0] = 0;
        if (!strcmp(pname, "level") && *sv && !strcmp(n->role, "heading")) snprintf(tmp, sizeof(tmp), " [level=%s]", sv);
        else if (!strcmp(pname, "checked") && (t || !strcmp(sv, "true"))) strcpy(tmp, " [checked]");
        else if (!strcmp(pname, "checked") && !strcmp(sv, "mixed")) strcpy(tmp, " [checked=mixed]");
        else if (!strcmp(pname, "pressed") && (t || !strcmp(sv, "true"))) strcpy(tmp, " [pressed]");
        else if (!strcmp(pname, "pressed") && !strcmp(sv, "mixed")) strcpy(tmp, " [pressed=mixed]");
        else if (!strcmp(pname, "expanded")) strcpy(tmp, t ? " [expanded]" : f ? " [collapsed]" : "");
        else if ((!strcmp(pname, "selected") || !strcmp(pname, "disabled") || !strcmp(pname, "focused") ||
                  !strcmp(pname, "required") || !strcmp(pname, "readonly") || !strcmp(pname, "modal")) && t)
            snprintf(tmp, sizeof(tmp), " [%s]", pname);
        else if (!strcmp(pname, "invalid") && *sv && strcmp(sv, "false") != 0) strcpy(tmp, " [invalid]");
        puts_(b, tmp);
    }
}

// Writes the node's line. Returns false when the node is skipped (its children are listed at the same depth).
// An unnamed node whose only child is text gets that text inline ("- listitem: First") and the child is consumed.
static bool emit(Builder* b, AxNode* n, u32 depth, const char* anc_name, const char* anc_value) {
    const char* role = n->role;
    static const char* const never[] = { "InlineTextBox", "RootWebArea", "WebArea", "ListMarker", "LineBreak", "Ignored" };
    if (n->ignored || role_in(role, never, ARRAY_COUNT(never))) return false;
    const bool unnamed = is_blank(n->name);
    const char* value = node_value(b, n);
    static const char* const anon[] = { "none", "generic", "presentation", "LabelText", "" };
    if (unnamed && role_in(role, anon, ARRAY_COUNT(anon))) return false;
    const bool text = !strcmp(role, "StaticText");
    if (text && (unnamed || (anc_name && *anc_name && contains(b, anc_name, n->name)) || (anc_value && !strcmp(anc_value, n->name))))
        return false;
    if (!text && unnamed && !*value && !n->child_count && !role_is_control(role)) return false;  // empty container

    for (u32 i = 0; i < depth; ++i) put(b, "  ", 2);
    if (text) {
        puts_(b, "- text: ");
        put_text(b, n->name, false);
    } else {
        puts_(b, "- ");
        puts_(b, role);
        if (!unnamed) {
            put(b, " ", 1);
            put_text(b, n->name, true);
        }
        put_states(b, n);
        if (n->backend) {
            char ref[40];
            snprintf(ref, sizeof(ref), " [ref=e%llu]", (unsigned long long)n->backend);
            puts_(b, ref);
            ++b->st.refs;
        }
        AxNode* inline_text = unnamed && !*value ? single_text_child(b, n) : nullptr;
        if (inline_text) {
            inline_text->visited = true;
            puts_(b, ": ");
            put_text(b, inline_text->name, false);
        } else if (*value && strcmp(value, n->name) != 0) {
            puts_(b, ": ");
            put_text(b, value, false);
        }
    }
    put(b, "\n", 1);
    ++b->st.lines;
    return true;
}

static bool collect(Builder* b, u32 arr) {
    const JsonDoc* d = b->d;
    for (u32 e = json_node(d, arr)->first; e != JSON_NONE; e = json_node(d, e)->next) {
        if (json_kind(d, e) != JSON_OBJECT) continue;
        const u32 idn = json_get(d, e, "nodeId");
        if (json_kind(d, idn) != JSON_STRING && json_kind(d, idn) != JSON_NUMBER) continue;
        AxNode* n = vec_push(&b->nodes);
        if (!n) return false;
        n->json = e;
        n->id = json_str(d, idn);
        n->role = ax_value_str(d, json_get(d, e, "role"));
        n->name = ax_value_str(d, json_get(d, e, "name"));
        const u32 ch = json_get(d, e, "childIds");
        n->children = json_kind(d, ch) == JSON_ARRAY ? json_node(d, ch)->first : JSON_NONE;
        n->child_count = json_kind(d, ch) == JSON_ARRAY ? json_node(d, ch)->count : 0;
        u64 backend = 0;
        if (json_u64(d, json_get(d, e, "backendDOMNodeId"), &backend)) n->backend = backend;
        bool ign = false;
        n->ignored = json_bool(d, json_get(d, e, "ignored"), &ign) && ign;
    }
    return true;
}

static void walk(Builder* b, u32 root, Frame* stack) {
    u32 sp = 0;
    AxNode* r = &b->nodes.data[root];
    r->visited = true;
    const bool shown = emit(b, r, 0, nullptr, nullptr);
    stack[sp++] = Frame{ root, r->children, shown ? 1u : 0u, shown ? r->name : nullptr, shown ? node_value(b, r) : nullptr };
    while (sp && !over_budget(b)) {
        Frame* f = &stack[sp - 1];
        if (f->next_child == JSON_NONE) { --sp; continue; }
        const u32 e = f->next_child;
        f->next_child = json_node(b->d, e)->next;
        const u32 ci = table_find(b, json_str(b->d, e));
        if (ci == ~0u || b->nodes.data[ci].visited) continue;
        AxNode* c = &b->nodes.data[ci];
        c->visited = true;
        if (f->depth > b->opt->max_depth) continue;
        const bool vis = emit(b, c, f->depth, f->name, f->value);
        if (c->children == JSON_NONE || role_pruned(c->role)) continue;
        if (sp == MAX_STACK) { b->st.truncated = true; continue; }
        const char* cv = node_value(b, c);
        stack[sp++] = Frame{ ci, c->children, vis ? f->depth + 1 : f->depth, vis && !is_blank(c->name) ? c->name : f->name,
                             vis && *cv ? cv : f->value };
    }
}

bool ax_snapshot_build(const char* json, u32 len, const AxSnapshotOptions* opt_in, Vec<char>* out, AxSnapshotStats* stats,
                       char* err, u32 err_cap) {
    AxSnapshotOptions defaults;
    const AxSnapshotOptions* opt = opt_in ? opt_in : &defaults;
    if (stats) *stats = {};
    if (err && err_cap) err[0] = 0;
    JsonDoc d = {};
    if (!json || !json_parse(&d, json, len)) {
        if (err && err_cap) snprintf(err, err_cap, "AX tree JSON: %s", json ? d.err : "null");
        json_free(&d);
        return false;
    }
    u32 obj = 0;
    if (json_kind(&d, json_get(&d, 0, "result")) == JSON_OBJECT) obj = json_get(&d, 0, "result");
    const u32 arr = json_get(&d, obj, "nodes");
    if (json_kind(&d, arr) != JSON_ARRAY) {
        if (err && err_cap) snprintf(err, err_cap, "AX tree JSON: no \"nodes\" array");
        json_free(&d);
        return false;
    }
    Builder b = {};
    b.d = &d;
    b.out = out;
    b.opt = opt;
    b.start = out->count;
    b.search_budget = SEARCH_BUDGET;
    Frame* stack = (Frame*)malloc(sizeof(Frame) * MAX_STACK);
    bool ok = stack && collect(&b, arr) && table_build(&b);
    if (ok) {
        b.st.nodes = b.nodes.count;
        // parentId links: nodes whose parent is unknown are roots (normally only the RootWebArea).
        for (u32 i = 0; i < b.nodes.count; ++i) {
            const u32 p = json_get(&d, b.nodes.data[i].json, "parentId");
            b.nodes.data[i].has_parent = json_kind(&d, p) != JSON_NULL && table_find(&b, json_str(&d, p)) != ~0u;
        }
        for (u32 i = 0; i < b.nodes.count && !over_budget(&b); ++i)
            if (!b.nodes.data[i].has_parent && !b.nodes.data[i].visited) walk(&b, i, stack);
        if (over_budget(&b)) {
            // Cut back to the last complete line, then mark.
            while (out->count > b.start && out->data[out->count - 1] != '\n') --out->count;
            b.st.truncated = true;
        }
        if (b.st.truncated) puts_(&b, "[snapshot truncated]\n");
        if (vec_reserve(out, out->count + 1)) out->data[out->count] = 0;
    } else if (err && err_cap) {
        snprintf(err, err_cap, "out of memory");
    }
    free(stack);
    vec_free(&b.nodes);
    vec_free(&b.table);
    json_free(&d);
    if (stats) *stats = b.st;
    return ok;
}

bool ax_ref_parse(const char* ref, u64* id) {
    if (!ref) return false;
    if (*ref == '[') ++ref;
    if (!strncmp(ref, "ref=", 4)) ref += 4;
    if (*ref != 'e') return false;
    ++ref;
    u64 v = 0;
    u32 n = 0;
    for (; *ref >= '0' && *ref <= '9'; ++ref, ++n) {
        if (v > (~0ull - 9) / 10) return false;
        v = v * 10 + (u64)(*ref - '0');
    }
    if (!n || v == 0 || (*ref && *ref != ']')) return false;
    *id = v;
    return true;
}
