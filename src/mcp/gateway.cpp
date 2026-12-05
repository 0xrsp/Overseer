// MCP gateway: per-caller child servers and the help / call tool bodies (see gateway.h).
#include "mcp/gateway.h"
#include "text/json2toon.h"
#include "zc/str.h"
#include "zc/jsonrpc.h"
#include <windows.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 CMDLINE_CAP = 2048;
constexpr u32 ENV_CAP = 2048;
constexpr u32 ENV_MAX = 8;
constexpr u32 INDEX_DESC_MAX = 120;         // help index: first line of a description, cut here
constexpr u32 HELP_NAMES_MAX = 16;          // help {tools}: schemas per call
constexpr u32 SUGGEST_MAX = 8;
constexpr u32 GONE_MAX = 32;             // callers whose child was closed under them (evicted / idle)

struct Child {
    char caller[MCP_CALLER_CAP];
    McpClient* client;          // null = free slot; the slot holds one reference
    u64 last_ms;
    u32 busy;                   // calls in flight
};

// A caller whose child was closed under it (evicted / idle): its next child's first result says so.
struct Gone {
    bool used;
    char caller[MCP_CALLER_CAP];
};

// The caller's child for one call (a reference of its own) and whether it was just started again after dying.
struct Lease {
    McpClient* client;
    bool restarted;
};
}  // namespace

struct Gateway {
    GatewayConf conf;
    char cmdline[CMDLINE_CAP];
    char env[ENV_CAP];          // the conf's lines, NUL-separated; env_ptrs point into it
    const char* env_ptrs[ENV_MAX];
    u32 env_count;
    char label[64];
    SRWLOCK lock;
    CRITICAL_SECTION start;     // one child starts at a time (and lists the tools once)
    Child kids[GW_CHILD_MAX];
    McpToolList tools;          // the server's commands (listed from the first child; same for every child)
    std::atomic<bool> have_tools;   // set (release) once `tools` is filled; never changes afterwards
    Gone gone[GONE_MAX];        // ring
    u32 gone_next;
};

u64 gateway_now_ms() { return GetTickCount64(); }

Gateway* gateway_create(const GatewayConf* conf) {
    if (!conf || !conf->cmdline || !conf->cmdline[0] || strlen(conf->cmdline) >= CMDLINE_CAP || !conf->classify) return nullptr;
    if (conf->env && strlen(conf->env) >= ENV_CAP) return nullptr;
    Gateway* g = (Gateway*)calloc(1, sizeof(Gateway));
    if (!g) return nullptr;
    g->conf = *conf;
    str_copy(g->cmdline, sizeof(g->cmdline), conf->cmdline);
    str_copy(g->env, sizeof(g->env), conf->env ? conf->env : "");
    for (char* e = g->env; *e && g->env_count < ENV_MAX;) {
        char* nl = strchr(e, '\n');
        if (nl) *nl = 0;
        if (strchr(e, '=')) g->env_ptrs[g->env_count++] = e;
        if (!nl) break;
        e = nl + 1;
    }
    g->conf.env = nullptr;
    str_copy(g->label, sizeof(g->label), conf->label ? conf->label : "the server");
    g->conf.cmdline = g->cmdline;
    g->conf.label = g->label;
    if (!g->conf.max_children || g->conf.max_children > GW_CHILD_MAX) g->conf.max_children = g->conf.max_children ? GW_CHILD_MAX : 4;
    if (!g->conf.idle_ms) g->conf.idle_ms = 15 * 60 * 1000;
    if (!g->conf.call_timeout_ms) g->conf.call_timeout_ms = 10 * 60 * 1000;
    if (!g->conf.start_timeout_ms) g->conf.start_timeout_ms = 30 * 1000;
    InitializeSRWLock(&g->lock);
    InitializeCriticalSection(&g->start);
    return g;
}

void gateway_destroy(Gateway* g) {
    if (!g) return;
    for (Child& k : g->kids)
        if (k.client) mcp_client_close(k.client);
    mcp_tool_list_free(&g->tools);
    DeleteCriticalSection(&g->start);
    free(g);
}

// [lock held] The caller's child is being closed under it: its next child says so.
static void note_gone(Gateway* g, const char* caller) {
    Gone* e = &g->gone[g->gone_next];
    e->used = true;
    str_copy(e->caller, sizeof(e->caller), caller);
    g->gone_next = (g->gone_next + 1) % GONE_MAX;
}

// [lock held] True (and forgotten) when the caller's previous child was closed under it.
static bool take_gone(Gateway* g, const char* caller) {
    for (Gone& e : g->gone) {
        if (!e.used || strcmp(e.caller, caller)) continue;
        e.used = false;
        return true;
    }
    return false;
}

u32 gateway_reap(Gateway* g, u64 now_ms) {
    if (!g) return 0;
    McpClient* idle[GW_CHILD_MAX];
    u32 n = 0;
    AcquireSRWLockExclusive(&g->lock);
    for (Child& k : g->kids) {
        if (!k.client || k.busy || now_ms - k.last_ms < g->conf.idle_ms) continue;
        idle[n++] = k.client;
        note_gone(g, k.caller);
        k = {};
    }
    ReleaseSRWLockExclusive(&g->lock);
    for (u32 i = 0; i < n; ++i) mcp_client_close(idle[i]);
    return n;
}

u32 gateway_child_count(Gateway* g) {
    u32 n = 0;
    AcquireSRWLockShared(&g->lock);
    for (const Child& k : g->kids) n += k.client != nullptr;
    ReleaseSRWLockShared(&g->lock);
    return n;
}

// The caller's live child with a reference taken, or null. Its dead children are taken out of their slots and closed
// (*restarted set) unless a call still runs on them (they fail, and the next call cleans up).
static McpClient* find_live(Gateway* g, const char* caller, bool* restarted) {
    McpClient* c = nullptr;
    McpClient* dead[GW_CHILD_MAX];
    u32 ndead = 0;
    AcquireSRWLockExclusive(&g->lock);
    for (Child& k : g->kids) {
        if (!k.client || strcmp(k.caller, caller)) continue;
        McpClientInfo info;
        mcp_client_info(k.client, &info);
        if (info.alive && !c) {
            c = k.client;
            mcp_client_addref(c);
            ++k.busy;
            k.last_ms = gateway_now_ms();
        } else if (!info.alive && !k.busy) {
            dead[ndead++] = k.client;
            k = {};
        }
    }
    ReleaseSRWLockExclusive(&g->lock);
    for (u32 i = 0; i < ndead; ++i) mcp_client_close(dead[i]);
    if (ndead) *restarted = true;
    return c;
}

static void release(Gateway* g, McpClient* c) {
    AcquireSRWLockExclusive(&g->lock);
    for (Child& k : g->kids) {
        if (k.client != c) continue;
        if (k.busy) --k.busy;
        k.last_ms = gateway_now_ms();
        break;
    }
    ReleaseSRWLockExclusive(&g->lock);
    mcp_client_release(c);
}

// Starts a child for `caller` and puts it in a slot (closing the least recently used idle child when all are taken).
static McpClient* start_child(Gateway* g, const char* caller, const volatile bool* cancel, bool* restarted, char* err, u32 cap) {
    McpClientOpts o = {};
    o.cmdline = g->cmdline;
    o.env = g->env_ptrs;
    o.env_count = g->env_count;
    o.start_timeout_ms = g->conf.start_timeout_ms;
    o.cancel = cancel;
    McpClient* c = mcp_client_start(&o, err, cap);
    if (!c) return nullptr;
    McpClient* evict = nullptr;
    Child* slot = nullptr;
    AcquireSRWLockExclusive(&g->lock);
    for (u32 i = 0; i < g->conf.max_children && !slot; ++i)
        if (!g->kids[i].client) slot = &g->kids[i];
    if (!slot) {        // all taken: the least recently used idle one goes
        for (u32 i = 0; i < g->conf.max_children; ++i) {
            Child* k = &g->kids[i];
            if (!k->busy && (!slot || k->last_ms < slot->last_ms)) slot = k;
        }
    }
    bool was_gone = false;
    if (slot) {
        evict = slot->client;
        if (evict) note_gone(g, slot->caller);
        was_gone = take_gone(g, caller);
        *slot = {};
        str_copy(slot->caller, sizeof(slot->caller), caller);
        slot->client = c;
        slot->busy = 1;
        slot->last_ms = gateway_now_ms();
        mcp_client_addref(c);       // the slot's reference + the lease's
    }
    ReleaseSRWLockExclusive(&g->lock);
    if (evict) mcp_client_close(evict);
    if (was_gone) *restarted = true;
    if (!slot) {
        mcp_client_close(c);
        snprintf(err, cap, "%u %s sessions are busy at once; try again when one of them is done", g->conf.max_children, g->label);
        return nullptr;
    }
    return c;
}

static bool acquire(Gateway* g, const char* caller, const volatile bool* cancel, Lease* out, char* err, u32 cap) {
    *out = {};
    out->client = find_live(g, caller, &out->restarted);
    if (out->client) return true;
    EnterCriticalSection(&g->start);
    out->client = find_live(g, caller, &out->restarted);     // started by another call meanwhile
    if (!out->client) out->client = start_child(g, caller, cancel, &out->restarted, err, cap);
    if (out->client && !g->have_tools.load(std::memory_order_acquire)) {
        McpToolList l = {};
        char lerr[256] = "";
        if (mcp_client_list_tools(out->client, &l, lerr, sizeof(lerr))) {
            g->tools = l;       // only here, under the start lock; readers wait for have_tools
            g->have_tools.store(true, std::memory_order_release);
        } else {
            mcp_tool_list_free(&l);
            snprintf(err, cap, "couldn't list %s's commands: %s", g->label, lerr);
            release(g, out->client);
            out->client = nullptr;
        }
    }
    LeaveCriticalSection(&g->start);
    return out->client != nullptr;
}

// ---- help / call ----

// The tool list is written once (before have_tools is set) and never changes afterwards: read without a lock.
static const McpToolInfo* find_tool(Gateway* g, const char* name) {
    for (u32 i = 0; i < g->tools.tools.count; ++i)
        if (!strcmp(g->tools.tools.data[i].name, name)) return &g->tools.tools.data[i];
    return nullptr;
}

static bool icontains(const char* hay, const char* needle) {
    const u32 n = (u32)strlen(needle);
    for (const char* p = hay; n && *p; ++p)
        if (!_strnicmp(p, needle, n)) return true;
    return false;
}

static void unknown_tool(Gateway* g, const char* name, McpToolResult* out) {
    mcp_result_error(out, "%s has no command \"%.80s\".", g->label, name);
    u32 n = 0;
    for (u32 i = 0; i < g->tools.tools.count && n < SUGGEST_MAX; ++i) {
        const char* t = g->tools.tools.data[i].name;
        if (!icontains(t, name) && !icontains(name, t)) continue;
        mcp_result_printf(out, n ? ", %s" : " Similar: %s", t);
        ++n;
    }
    mcp_result_printf(out, " Call help without arguments for the list.");
}

// First line of a description, at most INDEX_DESC_MAX bytes, not cut inside a UTF-8 sequence.
static u32 desc_head(const char* d) {
    u32 n = 0;
    while (d[n] && d[n] != '\n' && d[n] != '\r' && n < INDEX_DESC_MAX) ++n;
    if (d[n] && d[n] != '\n' && d[n] != '\r')
        while (n && ((u8)d[n] & 0xC0) == 0x80) --n;
    return n;
}

static void help_index(Gateway* g, McpToolResult* out) {
    const char* const* tn = g->conf.tool_names;
    mcp_result_printf(out, "%s commands (%u). Run one with %s / %s / %s {\"tool\": \"<command>\", \"args\": {...}}; "
                      "help {\"tools\": [\"<command>\", ...]} shows a command's arguments.\n",
                      g->label, g->tools.tools.count, tn[GW_QUERY], tn[GW_EDIT], tn[GW_EXPORT]);
    for (u8 cls = 0; cls < GW_CLASS_COUNT; ++cls) {
        mcp_result_printf(out, "\n%s: %s\n", tn[cls], g->conf.class_titles[cls]);
        for (u32 i = 0; i < g->tools.tools.count; ++i) {
            const McpToolInfo* t = &g->tools.tools.data[i];
            if (g->conf.classify(t->name, t->read_only, nullptr, 0) != cls) continue;
            const char* d = t->description.data ? t->description.data : "";
            mcp_result_printf(out, "  %s: %.*s\n", t->name, (int)desc_head(d), d);
        }
    }
}

static void help_tool(Gateway* g, const char* name, McpToolResult* out) {
    const McpToolInfo* t = find_tool(g, name);
    if (!t) {
        mcp_result_printf(out, "%s: unknown command\n\n", name);
        return;
    }
    const u8 cls = g->conf.classify(t->name, t->read_only, nullptr, 0);
    const char* tool_name = g->conf.tool_names[cls < GW_CLASS_COUNT ? cls : GW_EXPORT];
    const char* desc = t->description.data ? t->description.data : "";
    const char* schema = t->schema.data ? t->schema.data : "{}";
    const u32 slen = t->schema.data ? t->schema.count : 2;
    Vec<char> compact = {};
    if (json_to_toon_if_smaller(schema, slen, &compact, 128)) {
        mcp_result_printf(out, "%s (run with %s): %s\narguments:\n", t->name, tool_name, desc);
        mcp_result_text(out, compact.data, compact.count);
        mcp_result_text(out, "\n\n", 2);
        vec_free(&compact);
    } else {
        mcp_result_printf(out, "%s (run with %s): %s\narguments: ", t->name, tool_name, desc);
        mcp_result_text(out, schema, slen);
        mcp_result_text(out, "\n\n", 2);
    }
}

void gateway_help(Gateway* g, const char* caller, const JsonDoc* a, u32 obj, McpToolResult* out) {
    *out = {};
    if (!g->have_tools.load(std::memory_order_acquire)) {
        Lease l;
        char err[512] = "";
        if (!acquire(g, caller ? caller : "", nullptr, &l, err, sizeof(err))) {
            mcp_result_error(out, "%s isn't available: %s", g->label, err);
            return;
        }
        release(g, l.client);
    }
    const u32 names = a ? json_get(a, obj, "tools") : JSON_NONE;
    const u8 kind = names != JSON_NONE ? json_kind(a, names) : (u8)JSON_NULL;
    if (kind == JSON_STRING && json_str(a, names)[0]) {
        help_tool(g, json_str(a, names), out);
    } else if (kind == JSON_ARRAY && a->nodes.data[names].count) {
        u32 n = 0;
        for (u32 t = a->nodes.data[names].first; t != JSON_NONE && n < HELP_NAMES_MAX; t = a->nodes.data[t].next, ++n)
            help_tool(g, json_str(a, t), out);
    } else {
        help_index(g, out);
    }
}

static const char* class_reason(u8 cls) {
    return cls == GW_EDIT ? "changes the analysis database" : "writes files";
}

void gateway_call(Gateway* g, u8 cls, const char* caller, const JsonDoc* a, u32 obj, const volatile bool* cancel,
                  McpToolResult* out) {
    *out = {};
    const char* tool = json_str(a, json_get(a, obj, "tool"));
    if (!tool[0]) {
        mcp_result_error(out, "\"tool\" is required: the %s command to run (help lists them)", g->label);
        return;
    }
    // args: an object; a JSON string holding one is accepted too (models sometimes encode it twice).
    JsonDoc inner = {};
    const JsonDoc* ad = a;
    u32 an = json_get(a, obj, "args");
    if (json_kind(a, an) == JSON_STRING) {
        const char* s = json_str(a, an);
        if (!json_parse(&inner, s, (u32)strlen(s)) || json_kind(&inner, 0) != JSON_OBJECT) {
            json_free(&inner);
            mcp_result_error(out, "\"args\" must be an object with the command's arguments");
            return;
        }
        ad = &inner;
        an = 0;
    } else if (an != JSON_NONE && json_kind(a, an) != JSON_OBJECT && json_kind(a, an) != JSON_NULL) {
        mcp_result_error(out, "\"args\" must be an object with the command's arguments");
        return;
    }
    const bool has_args = an != JSON_NONE && json_kind(ad, an) == JSON_OBJECT;
    Lease l;
    char err[512] = "";
    if (!acquire(g, caller ? caller : "", cancel, &l, err, sizeof(err))) {
        json_free(&inner);
        mcp_result_error(out, "%s isn't available: %s", g->label, err);
        return;
    }
    const McpToolInfo* t = find_tool(g, tool);
    const u8 need = t ? g->conf.classify(t->name, t->read_only, has_args ? ad : nullptr, has_args ? an : 0) : GW_QUERY;
    if (!t) {
        unknown_tool(g, tool, out);
    } else if (need > cls) {
        mcp_result_error(out, "%s %s: run it with the %s tool instead.", tool, class_reason(need),
                         g->conf.tool_names[need < GW_CLASS_COUNT ? need : GW_EXPORT]);
    } else {
        Vec<char> args = {};
        JsonWriter w;
        jw_init(&w, &args);
        if (has_args) jrpc_write_value(&w, ad, an);
        else buf_append(&args, "{}", 2);
        McpCallOpts o = { g->conf.call_timeout_ms, cancel };
        mcp_client_call(l.client, tool, args.data, args.count, &o, out);
        vec_free(&args);
        if (l.restarted)
            mcp_result_printf(out, "\n\n(Note: %s was restarted since your last call, so its state is gone: open the binary again.)", g->label);
    }
    json_free(&inner);
    release(g, l.client);
}
