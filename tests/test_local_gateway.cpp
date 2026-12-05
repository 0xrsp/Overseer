// In-process MCP gateway (mcp/local_gateway.h): help index & schemas, format_schema hook, tier enforcement,
// args handling (object / omitted / null / stringified JSON / invalid), unknown command suggestions,
// omit_if_empty tiers, pass-through top-level tools (harness vs native core), and local_gateway_find.
#include "mcp/local_gateway.h"
#include "zc/str.h"
#include "test.h"
#include <string.h>

namespace {

constexpr u32 FLAG_BROWSER = 1;

void cmd_echo(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    const char* tag = user ? (const char*)user : "none";
    const char* who = json_str(a, json_get(a, obj, "who"));
    const bool valid_obj = a != nullptr && json_kind(a, obj) == JSON_OBJECT;
    mcp_result_printf(out, "%s:%s:%d", tag, who[0] ? who : "-", valid_obj ? 1 : 0);
}

void cmd_ask(void* user, const JsonDoc* a, u32 obj, McpToolResult* out) {
    const char* tag = user ? (const char*)user : "no-user";
    const char* q = json_str(a, json_get(a, obj, "question"));
    mcp_result_printf(out, "ask(%s):%s", tag, q);
}

u8 classify_ade_like(const McpToolDef* cmd, u32 flags, const JsonDoc* args, u32 obj) {
    // Argument-sensitive test case: `dynamic_cmd` escalates to act when write=true.
    if (!strcmp(cmd->name, "dynamic_cmd")) {
        bool wr = false;
        if (args && json_bool(args, json_get(args, obj, "write"), &wr) && wr) return LGW_ACT;
        return LGW_QUERY;
    }
    if (cmd->hints & MCP_TOOL_READONLY) return LGW_QUERY;
    if ((flags & FLAG_BROWSER) && strcmp(cmd->name, "browser_eval") != 0) return LGW_BROWSER;
    return LGW_ACT;
}

bool fake_toon_format(const char* json, u32 len, Vec<char>* out) {
    if (len < 20) return false;     // simulate falling back to raw JSON when tiny
    buf_printf(out, "TOON(%u bytes)", len);
    return true;
}

const char* call_core(const McpServerCore* core, const char* tool, const char* args, bool* err, Vec<char>* keep) {
    McpToolResult r = {};
    mcp_server_call(core, tool, args, (u32)strlen(args), &r);
    keep->count = 0;
    buf_append(keep, r.text.data ? r.text.data : "", r.text.count);
    vec_push(keep, '\0');
    *err = r.is_error;
    mcp_result_free(&r);
    return keep->data;
}

LocalGatewayConf make_conf(LocalGwFormatSchemaFn fmt = nullptr) {
    LocalGatewayConf c = {};
    c.server_name = "ade";
    c.server_version = "0.3.0";
    c.label = "ade";
    c.instructions = "Test gateway.";
    c.tiers[LGW_QUERY] = { "query", "Read-only commands.", "read-only", nullptr, MCP_TOOL_READONLY, false };
    c.tiers[LGW_BROWSER] = { "browser", "Browser actions.", "browser panel", nullptr, 0, true };
    c.tiers[LGW_ACT] = { "act", "Actions.", "actions", nullptr, 0, false };
    c.tier_count = 3;
    c.classify = classify_ade_like;
    c.format_schema = fmt;
    static char def_tag[] = "default";
    c.cmd_user = def_tag;
    return c;
}

}  // namespace

TEST(test_local_gateway_core, "mcp: local gateway help, tier routing, args, suggestions, passthrough") {
    // 140+ bytes description with UTF-8 at the cut boundary and a second line.
    const char* long_desc =
        "List chats in the app: open tabs and saved sessions with titles, states, accounts, models, efforts, "
        "extra \xC3\xA9\xC3\xA9\xC3\xA9 padding\nSecond line should not appear in index.";
    static char u_clist[] = "clist", u_bnav[] = "bnav", u_beval[] = "beval", u_cnew[] = "cnew", u_dyn[] = "dyn", u_pt[] = "pt-user";
    const LocalGatewayCmd cmds[] = {
        { { "chat_list", long_desc, R"({"type":"object","properties":{"who":{"type":"string"}}})", cmd_echo, MCP_TOOL_READONLY }, 0, u_clist },
        { { "browser_snapshot", "Read accessibility tree.", R"({"type":"object"})", cmd_echo, MCP_TOOL_READONLY }, FLAG_BROWSER, nullptr },
        { { "browser_navigate", "Open a URL in the tab.", R"({"type":"object","properties":{"who":{"type":"string"}}})", cmd_echo, 0 }, FLAG_BROWSER, u_bnav },
        { { "browser_eval", "Run JS in the page.", R"({"type":"object","properties":{"who":{"type":"string"}}})", cmd_echo, 0 }, FLAG_BROWSER, u_beval },
        { { "chat_new", "Start another agent chat.", R"({"type":"object","properties":{"who":{"type":"string"}}})", cmd_echo, 0 }, 0, u_cnew },
        { { "dynamic_cmd", "Query or act depending on args.", R"({"type":"object"})", cmd_echo, 0 }, 0, u_dyn },
    };
    const LocalGatewayCmd pass[] = {
        { { "ask_user", "Ask the user a question.", R"({"type":"object","properties":{"question":{"type":"string"}}})", cmd_ask, MCP_TOOL_READONLY }, 0, u_pt },
    };

    LocalGateway gw;
    LocalGatewayConf conf = make_conf();
    CHECK(local_gateway_init(&gw, &conf, cmds, (u32)ARRAY_COUNT(cmds), pass, (u32)ARRAY_COUNT(pass)));

    // Native core: help + query + browser + act (4 tools, no ask_user).
    CHECK(gw.native_core.tool_count == 4);
    CHECK(mcp_server_find(&gw.native_core, "help") && mcp_server_find(&gw.native_core, "help")->hints == MCP_TOOL_READONLY);
    CHECK(mcp_server_find(&gw.native_core, "query") && mcp_server_find(&gw.native_core, "query")->hints == MCP_TOOL_READONLY);
    CHECK(mcp_server_find(&gw.native_core, "browser") && mcp_server_find(&gw.native_core, "browser")->hints == 0);
    CHECK(mcp_server_find(&gw.native_core, "act") && mcp_server_find(&gw.native_core, "act")->hints == 0);
    CHECK(mcp_server_find(&gw.native_core, "ask_user") == nullptr);

    // Full (harness) core: 4 gateway tools + pass-through ask_user = 5 tools.
    CHECK(gw.full_core.tool_count == 5);
    CHECK(mcp_server_find(&gw.full_core, "ask_user") != nullptr);
    CHECK(mcp_server_find(&gw.full_core, "ask_user")->hints == MCP_TOOL_READONLY);

    // local_gateway_find locates registered commands only (not pass-through).
    CHECK(local_gateway_find(&gw, "browser_navigate") != nullptr);
    CHECK(local_gateway_find(&gw, "ask_user") == nullptr);
    CHECK(local_gateway_find(&gw, "missing") == nullptr);

    Vec<char> t = {};
    bool err = false;

    // Pass-through tool runs on full_core with its own user pointer.
    const char* r = call_core(&gw.full_core, "ask_user", R"({"question":"proceed?"})", &err, &t);
    CHECKF(!err && !strcmp(r, "ask(pt-user):proceed?"), "%s", r);

    // Help index: grouped by tier in order, first line cut <= 110 bytes, second line omitted.
    r = call_core(&gw.native_core, "help", "{}", &err, &t);
    CHECKF(!err && strstr(r, "ade commands (6)") && strstr(r, "query / browser / act"), "%s", r);
    const char* q_hdr = strstr(r, "\nquery: read-only\n");
    const char* cl = strstr(r, "  chat_list: ");
    const char* b_hdr = strstr(r, "\nbrowser: browser panel\n");
    const char* bn = strstr(r, "  browser_navigate: ");
    const char* a_hdr = strstr(r, "\nact: actions\n");
    const char* be = strstr(r, "  browser_eval: ");
    const char* cn = strstr(r, "  chat_new: ");
    CHECKF(q_hdr && cl && b_hdr && bn && a_hdr && be && cn, "%s", r);
    CHECK(q_hdr < cl && cl < b_hdr && b_hdr < bn && bn < a_hdr && a_hdr < be && be < cn);
    CHECK(!strstr(r, "Second line should not appear"));
    // Check chat_list line length is truncated <= 110 bytes for description.
    const char* cl_end = strchr(cl, '\n');
    CHECK(cl_end && (u32)(cl_end - (cl + strlen("  chat_list: "))) <= 110);

    // Help lookup: array of names (known + unknown) and single string.
    r = call_core(&gw.native_core, "help", R"({"tools":["browser_navigate","nope"]})", &err, &t);
    CHECKF(!err && strstr(r, "browser_navigate (run with browser): Open a URL") && strstr(r, "arguments: {\"type\":\"object\"") &&
           strstr(r, "nope: unknown command"), "%s", r);
    r = call_core(&gw.native_core, "help", R"({"tools":"browser_eval"})", &err, &t);
    CHECKF(!err && strstr(r, "browser_eval (run with act): Run JS"), "%s", r);

    // Tier enforcement:
    // - query accepts RO commands, rejects browser & act commands naming the right tool.
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_list","args":{"who":"ada"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "clist:ada:1"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"browser_snapshot"})", &err, &t);
    CHECKF(!err && !strcmp(r, "default:-:1"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"browser_navigate"})", &err, &t);
    CHECKF(err && strstr(r, "browser_navigate requires the browser tool instead"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"browser_eval"})", &err, &t);
    CHECKF(err && strstr(r, "browser_eval requires the act tool instead"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_new"})", &err, &t);
    CHECKF(err && strstr(r, "chat_new requires the act tool instead"), "%s", r);

    // - browser accepts browser & query commands, rejects browser_eval & chat_new.
    r = call_core(&gw.native_core, "browser", R"({"tool":"browser_navigate","args":{"who":"home"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "bnav:home:1"), "%s", r);
    r = call_core(&gw.native_core, "browser", R"({"tool":"chat_list","args":{"who":"lower"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "clist:lower:1"), "%s", r);
    r = call_core(&gw.native_core, "browser", R"({"tool":"browser_eval","args":{"who":"x"}})", &err, &t);
    CHECKF(err && strstr(r, "browser_eval requires the act tool instead"), "%s", r);
    r = call_core(&gw.native_core, "browser", R"({"tool":"chat_new"})", &err, &t);
    CHECKF(err && strstr(r, "chat_new requires the act tool instead"), "%s", r);

    // - act accepts all tiers.
    r = call_core(&gw.native_core, "act", R"({"tool":"browser_eval","args":{"who":"ok"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "beval:ok:1"), "%s", r);
    r = call_core(&gw.native_core, "act", R"({"tool":"browser_navigate","args":{"who":"ok"}})", &err, &t);
    CHECKF(!err && !strcmp(r, "bnav:ok:1"), "%s", r);
    r = call_core(&gw.native_core, "act", R"({"tool":"chat_list"})", &err, &t);
    CHECKF(!err && !strcmp(r, "clist:-:1"), "%s", r);

    // - argument-sensitive tier classification.
    r = call_core(&gw.native_core, "query", R"({"tool":"dynamic_cmd","args":{"write":false}})", &err, &t);
    CHECKF(!err && !strcmp(r, "dyn:-:1"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"dynamic_cmd","args":{"write":true}})", &err, &t);
    CHECKF(err && strstr(r, "dynamic_cmd requires the act tool instead"), "%s", r);
    r = call_core(&gw.native_core, "act", R"({"tool":"dynamic_cmd","args":{"write":true}})", &err, &t);
    CHECKF(!err && !strcmp(r, "dyn:-:1"), "%s", r);

    // args forms: omitted, null, stringified JSON object, invalid types.
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_list","args":null})", &err, &t);
    CHECKF(!err && !strcmp(r, "clist:-:1"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_list","args":"{\"who\":\"str\"}"})", &err, &t);
    CHECKF(!err && !strcmp(r, "clist:str:1"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_list","args":5})", &err, &t);
    CHECKF(err && strstr(r, "must be an object"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_list","args":[1,2]})", &err, &t);
    CHECKF(err && strstr(r, "must be an object"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_list","args":"[1]"})", &err, &t);
    CHECKF(err && strstr(r, "must be an object"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({"tool":"chat_list","args":"{bad"})", &err, &t);
    CHECKF(err && strstr(r, "must be an object"), "%s", r);
    r = call_core(&gw.native_core, "query", R"({})", &err, &t);
    CHECKF(err && strstr(r, "\"tool\" is required"), "%s", r);

    // Unknown command with case-insensitive similar suggestions.
    r = call_core(&gw.native_core, "query", R"({"tool":"BROWSER"})", &err, &t);
    CHECKF(err && strstr(r, "no command \"BROWSER\"") && strstr(r, "Similar:") &&
           strstr(r, "browser_snapshot") && strstr(r, "browser_navigate") && strstr(r, "browser_eval"), "%s", r);

    vec_free(&t);
}

TEST(test_local_gateway_omit_and_format, "mcp: local gateway omit_if_empty tier, format_schema hook, invalid init") {
    const LocalGatewayCmd cmds[] = {
        { { "chat_list", "List chats.", R"({"type":"object","properties":{"limit":{"type":"integer"}}})", cmd_echo, MCP_TOOL_READONLY }, 0, nullptr },
        { { "ping", "Tiny schema.", R"({"type":"object"})", cmd_echo, MCP_TOOL_READONLY }, 0, nullptr },
        { { "chat_new", "Start a chat.", R"({"type":"object","properties":{"prompt":{"type":"string"}}})", cmd_echo, 0 }, 0, nullptr },
    };

    LocalGateway gw;
    LocalGatewayConf conf = make_conf(fake_toon_format);
    CHECK(local_gateway_init(&gw, &conf, cmds, (u32)ARRAY_COUNT(cmds)));

    // No browser commands registered → browser tier omitted (3 tools: help, query, act).
    CHECK(gw.native_core.tool_count == 3);
    CHECK(mcp_server_find(&gw.native_core, "help") != nullptr);
    CHECK(mcp_server_find(&gw.native_core, "query") != nullptr);
    CHECK(mcp_server_find(&gw.native_core, "browser") == nullptr);
    CHECK(mcp_server_find(&gw.native_core, "act") != nullptr);

    Vec<char> t = {};
    bool err = false;
    const char* r = call_core(&gw.native_core, "help", "{}", &err, &t);
    CHECKF(!err && strstr(r, "query / act") && !strstr(r, "\nbrowser:"), "%s", r);

    // format_schema hook applied when it returns true, falls back to raw JSON when false.
    r = call_core(&gw.native_core, "help", R"({"tools":["chat_list","ping"]})", &err, &t);
    CHECKF(!err && strstr(r, "arguments: TOON(") && strstr(r, "ping (run with query): Tiny schema.\narguments: {\"type\":\"object\"}"), "%s", r);

    // Invalid configs fail cleanly.
    LocalGateway bad;
    LocalGatewayConf bad_conf = conf;
    bad_conf.classify = nullptr;
    CHECK(!local_gateway_init(&bad, &bad_conf, cmds, (u32)ARRAY_COUNT(cmds)));
    bad_conf = conf;
    bad_conf.tier_count = 0;
    CHECK(!local_gateway_init(&bad, &bad_conf, cmds, (u32)ARRAY_COUNT(cmds)));
    bad_conf.tier_count = LGW_TIER_MAX + 1;
    CHECK(!local_gateway_init(&bad, &bad_conf, cmds, (u32)ARRAY_COUNT(cmds)));
    CHECK(!local_gateway_init(&bad, &conf, nullptr, 1));
    CHECK(!local_gateway_init(&bad, &conf, cmds, (u32)ARRAY_COUNT(cmds), nullptr, 1));

    vec_free(&t);
}
