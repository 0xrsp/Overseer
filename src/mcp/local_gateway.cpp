// In-process MCP gateway: help index / schema lookup and tier-checked command dispatch (see local_gateway.h).
#include "mcp/local_gateway.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>

namespace {

constexpr u32 INDEX_DESC_MAX = 110;         // help index: first line of a description, cut here
constexpr u32 HELP_NAMES_MAX = 16;          // help {tools}: schemas per call
constexpr u32 SUGGEST_MAX = 8;

const char DEFAULT_HELP_DESC[] =
    "List available commands grouped by tool (no arguments), or return descriptions and argument schemas for named "
    "commands. Check a command's arguments here before first use.";

const char DEFAULT_HELP_SCHEMA[] =
    R"J({"type":"object","properties":{"tools":{"type":"array","items":{"type":"string"},)J"
    R"J("description":"Commands to show the arguments of. Omit for the command index."}}})J";

const char DEFAULT_CALL_SCHEMA[] =
    R"J({"type":"object","properties":{)J"
    R"J("tool":{"type":"string","description":"Command name (call help for the list)"},)J"
    R"J("args":{"type":"object","description":"Command arguments (call help for schemas)"})J"
    R"J(},"required":["tool"]})J";

char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c; }

bool icontains(const char* hay, const char* needle) {
    const u32 n = (u32)strlen(needle);
    if (!n) return false;
    for (const char* p = hay; *p; ++p) {
        u32 i = 0;
        while (i < n && p[i] && ascii_lower(p[i]) == ascii_lower(needle[i])) ++i;
        if (i == n) return true;
    }
    return false;
}

// First line of a description, at most INDEX_DESC_MAX bytes, never split inside a UTF-8 sequence.
u32 desc_head(const char* d) {
    u32 n = 0;
    while (d[n] && d[n] != '\n' && d[n] != '\r' && n < INDEX_DESC_MAX) ++n;
    if (d[n] && d[n] != '\n' && d[n] != '\r')
        while (n && ((u8)d[n] & 0xC0) == 0x80) --n;
    return n;
}

u8 clamp_tier(const LocalGateway* g, u8 tier) {
    return tier < g->conf.tier_count ? tier : (u8)(g->conf.tier_count - 1);
}

const char* tier_tool_name(const LocalGateway* g, u8 tier) {
    const u8 t = clamp_tier(g, tier);
    for (u8 i = t; i < g->conf.tier_count; ++i)
        if (g->tier_active[i] && g->conf.tiers[i].name) return g->conf.tiers[i].name;
    for (u8 i = (u8)g->conf.tier_count; i-- > 0;)
        if (g->tier_active[i] && g->conf.tiers[i].name) return g->conf.tiers[i].name;
    return g->conf.tiers[t].name ? g->conf.tiers[t].name : "act";
}

void unknown_tool(const LocalGateway* g, const char* name, McpToolResult* out) {
    mcp_result_error(out, "%s has no command \"%.80s\".", g->conf.label, name);
    u32 n = 0;
    for (u32 i = 0; i < g->cmd_count && n < SUGGEST_MAX; ++i) {
        const char* t = g->cmds[i].def.name;
        if (!t || (!icontains(t, name) && !icontains(name, t))) continue;
        mcp_result_printf(out, n ? ", %s" : " Similar: %s", t);
        ++n;
    }
    mcp_result_printf(out, " Call help without arguments for the list.");
}

void help_index(const LocalGateway* g, McpToolResult* out) {
    mcp_result_printf(out, "%s commands (%u). Run one with ", g->conf.label, g->cmd_count);
    u32 shown = 0;
    for (u32 t = 0; t < g->conf.tier_count; ++t) {
        if (!g->tier_active[t]) continue;
        mcp_result_printf(out, "%s%s", shown++ ? " / " : "", g->conf.tiers[t].name);
    }
    mcp_result_printf(out, " {\"tool\": \"<command>\", \"args\": {...}}; "
                           "help {\"tools\": [\"<command>\", ...]} shows a command's arguments.\n");
    for (u32 t = 0; t < g->conf.tier_count; ++t) {
        if (!g->tier_active[t]) continue;
        const char* title = g->conf.tiers[t].title;
        if (title && title[0]) mcp_result_printf(out, "\n%s: %s\n", g->conf.tiers[t].name, title);
        else mcp_result_printf(out, "\n%s:\n", g->conf.tiers[t].name);
        for (u32 i = 0; i < g->cmd_count; ++i) {
            const LocalGatewayCmd* c = &g->cmds[i];
            if (clamp_tier(g, g->conf.classify(&c->def, c->flags, nullptr, 0)) != t) continue;
            const char* d = c->def.description ? c->def.description : "";
            mcp_result_printf(out, "  %s: %.*s\n", c->def.name, (int)desc_head(d), d);
        }
    }
}

void help_tool(const LocalGateway* g, const char* name, McpToolResult* out) {
    const LocalGatewayCmd* c = local_gateway_find(g, name);
    if (!c) {
        mcp_result_printf(out, "%s: unknown command\n\n", name);
        return;
    }
    const u8 cls = clamp_tier(g, g->conf.classify(&c->def, c->flags, nullptr, 0));
    const char* desc = c->def.description ? c->def.description : "";
    const char* raw_schema = (c->def.input_schema_json && c->def.input_schema_json[0]) ? c->def.input_schema_json : "{}";
    const u32 raw_len = (u32)strlen(raw_schema);
    Vec<char> formatted = {};
    const char* schema_str = raw_schema;
    u32 schema_len = raw_len;
    if (g->conf.format_schema && g->conf.format_schema(raw_schema, raw_len, &formatted) && formatted.count) {
        schema_str = formatted.data;
        schema_len = formatted.count;
    }
    mcp_result_printf(out, "%s (run with %s): %s\narguments: %.*s\n\n",
                      c->def.name, tier_tool_name(g, cls), desc, (int)schema_len, schema_str);
    vec_free(&formatted);
}

// ---- trampolines for McpToolDef::fn (receive LocalGateway* in `user`) ----

void fn_help(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    local_gateway_help((const LocalGateway*)user, a, obj, out);
}

template <u8 Tier>
void fn_tier(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    local_gateway_call((const LocalGateway*)user, Tier, a, obj, out);
}

template <u32 Index>
void fn_pass(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    const LocalGateway* g = (const LocalGateway*)user;
    if (!g || Index >= g->passthrough_count || !g->passthrough[Index].def.fn) {
        mcp_result_error(out, "pass-through tool is not configured");
        return;
    }
    const LocalGatewayCmd* p = &g->passthrough[Index];
    p->def.fn(p->user ? p->user : g->conf.cmd_user, a, obj, out);
}

using ToolFn = decltype(McpToolDef::fn);
const ToolFn TIER_FNS[LGW_TIER_MAX] = { fn_tier<0>, fn_tier<1>, fn_tier<2>, fn_tier<3> };
const ToolFn PASS_FNS[LGW_PASSTHROUGH_MAX] = {
    fn_pass<0>, fn_pass<1>, fn_pass<2>, fn_pass<3>,
    fn_pass<4>, fn_pass<5>, fn_pass<6>, fn_pass<7>,
};

}  // namespace

bool local_gateway_init(LocalGateway* g, const LocalGatewayConf* conf,
                        const LocalGatewayCmd* cmds, u32 cmd_count,
                        const LocalGatewayCmd* passthrough, u32 passthrough_count) {
    if (!g) return false;
    *g = {};
    if (!conf || !conf->classify || !conf->tier_count || conf->tier_count > LGW_TIER_MAX) return false;
    if (cmd_count > LGW_CMD_MAX || (cmd_count && !cmds)) return false;
    if (passthrough_count > LGW_PASSTHROUGH_MAX || (passthrough_count && !passthrough)) return false;

    g->conf = *conf;
    if (!g->conf.server_name || !g->conf.server_name[0]) g->conf.server_name = "local";
    if (!g->conf.server_version || !g->conf.server_version[0]) g->conf.server_version = "0.1.0";
    if (!g->conf.label || !g->conf.label[0]) g->conf.label = g->conf.server_name;
    if (!g->conf.help_desc) g->conf.help_desc = DEFAULT_HELP_DESC;
    if (!g->conf.help_schema) g->conf.help_schema = DEFAULT_HELP_SCHEMA;

    for (u32 i = 0; i < cmd_count; ++i) {
        if (!cmds[i].def.name || !cmds[i].def.name[0] || !cmds[i].def.fn) continue;
        g->cmds[g->cmd_count++] = cmds[i];
    }
    for (u32 i = 0; i < passthrough_count; ++i) {
        if (!passthrough[i].def.name || !passthrough[i].def.name[0] || !passthrough[i].def.fn) continue;
        g->passthrough[g->passthrough_count++] = passthrough[i];
    }

    // Determine which tiers are exposed (omit_if_empty skips tiers with zero commands).
    u32 tier_counts[LGW_TIER_MAX] = {};
    for (u32 i = 0; i < g->cmd_count; ++i) {
        const u8 cls = clamp_tier(g, g->conf.classify(&g->cmds[i].def, g->cmds[i].flags, nullptr, 0));
        ++tier_counts[cls];
    }
    u32 active_tiers = 0;
    for (u32 t = 0; t < g->conf.tier_count; ++t) {
        const LocalGatewayTier* td = &g->conf.tiers[t];
        if (!td->name || !td->name[0]) continue;
        if (td->omit_if_empty && !tier_counts[t]) continue;
        g->tier_active[t] = true;
        ++active_tiers;
    }
    if (!active_tiers) return false;

    // Native tools: help + active tiers.
    g->native_tools[g->native_tool_count++] = {
        "help", g->conf.help_desc, g->conf.help_schema, fn_help, MCP_TOOL_READONLY
    };
    for (u32 t = 0; t < g->conf.tier_count; ++t) {
        if (!g->tier_active[t]) continue;
        const LocalGatewayTier* td = &g->conf.tiers[t];
        g->native_tools[g->native_tool_count++] = {
            td->name,
            td->description ? td->description : "",
            td->schema ? td->schema : DEFAULT_CALL_SCHEMA,
            TIER_FNS[t],
            td->hints
        };
    }

    // Full tools: native tools + pass-through top-level tools.
    for (u32 i = 0; i < g->native_tool_count; ++i)
        g->full_tools[g->full_tool_count++] = g->native_tools[i];
    for (u32 i = 0; i < g->passthrough_count; ++i) {
        const McpToolDef* d = &g->passthrough[i].def;
        g->full_tools[g->full_tool_count++] = {
            d->name, d->description, d->input_schema_json, PASS_FNS[i], d->hints
        };
    }

    g->native_core = {
        g->conf.server_name, g->conf.server_version, g->conf.instructions,
        g->native_tools, g->native_tool_count, g, nullptr, 0, g->conf.caller_method
    };
    g->full_core = g->native_core;
    g->full_core.tools = g->full_tools;
    g->full_core.tool_count = g->full_tool_count;
    return true;
}

const LocalGatewayCmd* local_gateway_find(const LocalGateway* g, const char* name) {
    if (!g || !name || !name[0]) return nullptr;
    for (u32 i = 0; i < g->cmd_count; ++i)
        if (!strcmp(g->cmds[i].def.name, name)) return &g->cmds[i];
    return nullptr;
}

void local_gateway_help(const LocalGateway* g, const JsonDoc* a, u32 obj, McpToolResult* out) {
    *out = {};
    if (!g) {
        mcp_result_error(out, "gateway is not initialized");
        return;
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

void local_gateway_call(const LocalGateway* g, u8 tier, const JsonDoc* a, u32 obj, McpToolResult* out) {
    *out = {};
    if (!g) {
        mcp_result_error(out, "gateway is not initialized");
        return;
    }
    const char* tool = a ? json_str(a, json_get(a, obj, "tool")) : "";
    if (!tool[0]) {
        mcp_result_error(out, "\"tool\" is required: the %s command to run (help lists them).", g->conf.label);
        return;
    }
    // args: an object (optional, defaults to {}); a JSON string holding an object is accepted too.
    JsonDoc inner = {};
    const JsonDoc* ad = a;
    u32 an = a ? json_get(a, obj, "args") : JSON_NONE;
    if (an != JSON_NONE && json_kind(a, an) == JSON_STRING) {
        const char* s = json_str(a, an);
        if (!json_parse(&inner, s, (u32)strlen(s)) || json_kind(&inner, 0) != JSON_OBJECT) {
            json_free(&inner);
            mcp_result_error(out, "\"args\" must be an object with the command's arguments.");
            return;
        }
        ad = &inner;
        an = 0;
    } else if (an == JSON_NONE || json_kind(a, an) == JSON_NULL) {
        json_parse(&inner, "{}", 2);
        ad = &inner;
        an = 0;
    } else if (json_kind(a, an) != JSON_OBJECT) {
        mcp_result_error(out, "\"args\" must be an object with the command's arguments.");
        return;
    }
    const LocalGatewayCmd* c = local_gateway_find(g, tool);
    if (!c) {
        unknown_tool(g, tool, out);
    } else {
        const u8 need = clamp_tier(g, g->conf.classify(&c->def, c->flags, ad, an));
        if (need > tier) {
            mcp_result_error(out, "%s requires the %s tool instead.", c->def.name, tier_tool_name(g, need));
        } else {
            c->def.fn(c->user ? c->user : g->conf.cmd_user, ad, an, out);
        }
    }
    json_free(&inner);
}
