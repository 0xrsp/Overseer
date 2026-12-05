// Hub tool snapshots, namespaced names and calls (see hub.h).
#include "mcp/hub_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 NAME_MAX_LEN = 64;    // OpenAI's function name limit (Anthropic allows 128)

struct Entry {
    char name[NAME_MAX_LEN + 1];
    const HubServer* s;
    const McpToolInfo* tool;        // remote
    const McpToolDef* def;          // local
};
}  // namespace

static u32 fnv32(const char* a, const char* b) {
    u32 h = 2166136261u;
    for (const char* p = a; *p; ++p) h = (h ^ (u8)*p) * 16777619u;
    h = (h ^ 0x1F) * 16777619u;
    for (const char* p = b; *p; ++p) h = (h ^ (u8)*p) * 16777619u;
    return h;
}

void mcp_hub_tool_name(const char* server, const char* tool, char* out, u32 cap) {
    char full[512];
    snprintf(full, sizeof(full), "mcp__%s__%s", server, tool);
    for (char* p = full + 5; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) *p = '_';
    }
    if (strlen(full) > NAME_MAX_LEN) snprintf(full + NAME_MAX_LEN - 9, 10, "_%08x", fnv32(server, tool));
    strncpy_s(out, cap, full, _TRUNCATE);
}

// "mcp__<name>__" sanitized like mcp_hub_tool_name (no length cut: only a prefix is compared).
static void namespace_prefix(const char* server, char* out, u32 cap) {
    snprintf(out, cap, "mcp__%s__", server);
    for (char* p = out + 5; *p; ++p) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) *p = '_';
    }
}

static bool shadows(const char* configured, const char* local) {
    char a[160], b[160];
    namespace_prefix(configured, a, sizeof(a));
    namespace_prefix(local, b, sizeof(b));
    return !_strnicmp(a, b, strlen(b));
}

bool hub_name_reserved_locked(const char* name) {
    static const char* const RESERVED[] = { "ade", "peregrine" };     // our in-process servers (app/ade_mcp, peregrine)
    for (const char* r : RESERVED)
        if (shadows(name, r)) return true;
    for (u32 i = 0; i < MCP_HUB_MAX_SERVERS; ++i) {
        const HubServer* s = &g_hub.servers[i];
        if (s->used && s->local && shadows(name, s->name)) return true;
    }
    return false;
}

static int cmp_entry(const void* a, const void* b) {
    return strcmp(((const Entry*)a)->name, ((const Entry*)b)->name);
}

void hub_snap_release(HubSnap* s) {
    if (!s || InterlockedDecrement(&s->refs) != 0) return;
    free(s->tools);
    free(s->specs);
    free(s->strings);
    free(s);
}

static u32 slen(const char* s) { return s ? (u32)strlen(s) + 1 : 1; }

void hub_rebuild_locked() {
    u32 n = 0;
    for (u32 i = 0; i < MCP_HUB_MAX_SERVERS; ++i) {
        const HubServer* s = &g_hub.servers[i];
        if (s->used && s->status == MCP_READY) n += s->local ? s->core->tool_count : s->tools.tools.count;
    }
    // Locals go first so that a name collision (first one wins) never hands one of our tool names to a configured
    // server; configured servers inside a local namespace are left out altogether.
    u32 order[MCP_HUB_MAX_SERVERS], norder = 0;
    for (u32 pass = 0; pass < 2; ++pass)
        for (u32 i = 0; i < MCP_HUB_MAX_SERVERS; ++i) {
            const HubServer* s = &g_hub.servers[i];
            if (!s->used || s->status != MCP_READY || s->local != (pass == 0)) continue;
            if (!s->local && hub_name_reserved_locked(s->name)) continue;
            order[norder++] = i;
        }
    Entry* e = (Entry*)calloc(n ? n : 1, sizeof(Entry));
    HubSnap* snap = (HubSnap*)calloc(1, sizeof(HubSnap));
    if (!e || !snap) {
        free(e);
        free(snap);
        return;     // keep the old snapshot
    }
    u32 k = 0;
    u64 bytes = 0;
    for (u32 oi = 0; oi < norder; ++oi) {
        const HubServer* s = &g_hub.servers[order[oi]];
        const u32 count = s->local ? s->core->tool_count : s->tools.tools.count;
        for (u32 t = 0; t < count; ++t) {
            Entry* x = &e[k];
            x->s = s;
            if (s->local) x->def = &s->core->tools[t];
            else x->tool = &s->tools.tools.data[t];
            const char* tname = s->local ? x->def->name : x->tool->name;
            mcp_hub_tool_name(s->name, tname, x->name, sizeof(x->name));
            bool dup = false;
            for (u32 j = 0; j < k && !dup; ++j) dup = !strcmp(e[j].name, x->name);
            if (dup) continue;      // two tools that sanitize to the same name: the first one wins
            const char* desc = s->local ? x->def->description : x->tool->description.data;
            const char* schema = s->local ? x->def->input_schema_json : x->tool->schema.data;
            bytes += slen(x->name) + slen(desc) + slen(schema) + slen(s->name) + slen(tname);
            ++k;
        }
    }
    qsort(e, k, sizeof(Entry), cmp_entry);
    snap->tools = (McpHubTool*)calloc(k ? k : 1, sizeof(McpHubTool));
    snap->specs = (ToolSpec*)calloc(k ? k : 1, sizeof(ToolSpec));
    snap->strings = bytes < 0x7FFFFFFF ? (char*)malloc(bytes ? (size_t)bytes : 1) : nullptr;
    if (!snap->tools || !snap->specs || !snap->strings) {
        free(snap->tools);
        free(snap->specs);
        free(snap->strings);
        free(snap);
        free(e);
        return;
    }
    char* p = snap->strings;
    auto put = [&](const char* s) {
        const char* at = p;
        const u32 l = slen(s);
        if (s) memcpy(p, s, l);
        else *p = 0;
        p += l;
        return at;
    };
    for (u32 i = 0; i < k; ++i) {
        const Entry* x = &e[i];
        McpHubTool* t = &snap->tools[i];
        const bool local = x->s->local;
        t->name = put(x->name);
        t->description = put(local ? x->def->description : x->tool->description.data);
        t->schema = put(local ? x->def->input_schema_json : x->tool->schema.data);
        t->server = put(x->s->name);
        t->tool = put(local ? x->def->name : x->tool->name);
        t->hints = local ? x->def->hints : 0;
        snap->specs[i] = ToolSpec{ t->name, t->description, t->schema };
    }
    free(e);
    snap->refs = 1;
    snap->pub.tools = snap->tools;
    snap->pub.specs = snap->specs;
    snap->pub.count = k;
    snap->pub.version = (u32)InterlockedIncrement(&g_hub.version);
    HubSnap* old = g_hub.snap;
    g_hub.snap = snap;
    hub_snap_release(old);
}

void hub_notify() {
    InterlockedIncrement(&g_hub.version);
    AcquireSRWLockShared(&g_hub.lock);
    void (*fn)(void*) = g_hub.listener;
    void* user = g_hub.listener_user;
    ReleaseSRWLockShared(&g_hub.lock);
    if (fn) fn(user);
}

McpToolSnapshot* mcp_hub_tools() {
    AcquireSRWLockShared(&g_hub.lock);
    HubSnap* s = g_hub.snap;
    if (s) InterlockedIncrement(&s->refs);
    ReleaseSRWLockShared(&g_hub.lock);
    return s ? &s->pub : nullptr;
}

void mcp_hub_tools_release(McpToolSnapshot* s) {
    hub_snap_release((HubSnap*)s);
}

bool mcp_hub_call(const char* name, const char* args_json, u32 args_len, McpToolResult* out, const volatile bool* cancel,
                  u32 timeout_ms) {
    *out = {};
    char tool[256] = "", server[64] = "";
    const McpServerCore* core = nullptr;
    McpClient* client = nullptr;
    u8 status = MCP_STOPPED;
    bool found = false;
    AcquireSRWLockShared(&g_hub.lock);
    const HubSnap* snap = g_hub.snap;
    for (u32 i = 0; snap && i < snap->pub.count && !found; ++i) {
        if (strcmp(snap->tools[i].name, name)) continue;
        found = true;
        strncpy_s(tool, snap->tools[i].tool, _TRUNCATE);
        strncpy_s(server, snap->tools[i].server, _TRUNCATE);
    }
    for (u32 i = 0; found && i < MCP_HUB_MAX_SERVERS; ++i) {
        HubServer* s = &g_hub.servers[i];
        if (!s->used || strcmp(s->name, server)) continue;
        status = s->status;
        if (s->status != MCP_READY) break;
        if (s->local) core = s->core;
        else if ((client = s->client) != nullptr) mcp_client_addref(client);
        break;
    }
    ReleaseSRWLockShared(&g_hub.lock);
    if (!found) {
        mcp_result_error(out, "unknown MCP tool: %.100s", name);
        return false;
    }
    if (core) return mcp_server_call(core, tool, args_json, args_len, out);
    if (!client) {
        mcp_result_error(out, "the MCP server \"%s\" is %s", server, status == MCP_STARTING ? "still starting" : "not running");
        return false;
    }
    McpCallOpts o = { timeout_ms, cancel };
    const bool ok = mcp_client_call(client, tool, args_json, args_len, &o, out);
    mcp_client_release(client);
    return ok;
}
