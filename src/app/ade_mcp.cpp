// The "ade" MCP server: tool tables from every module assembled into an in-process LocalGateway (help / query /
// browser / act, plus top-level ask_user on the harness pipe), registered with the hub and served on a named pipe
// for harness agents (see ade_mcp.h).
#include "app/ade_mcp.h"
#include "agent/harness.h"
#include "app/cef_browser.h"
#include "app/panel.h"
#include "mcp/bridge.h"
#include "mcp/hub.h"
#include "mcp/local_gateway.h"
#include "text/json2toon.h"
#include "zc/mcp_server.h"
#include <atomic>
#include <string.h>

namespace {

const char INSTRUCTIONS_WITH_BROWSER[] =
    "Overseer app tools (chats, projects, settings, UI, embedded browser). Use query (read-only), "
    "browser (navigate/interact), act (manage chats/projects/settings/browser_eval), and help to inspect "
    "commands and argument schemas.";

const char INSTRUCTIONS_NO_BROWSER[] =
    "Overseer app tools (chats, projects, settings, UI). Use query (read-only), "
    "act (manage chats/projects/settings/UI), and help to inspect commands and argument schemas.";

const char HELP_DESC[] =
    "List Overseer (ade) commands grouped by tool (no arguments), or return descriptions and argument schemas for "
    "named commands. Check a command's arguments here before first use.";

const char HELP_SCHEMA[] =
    R"J({"type":"object","properties":{"tools":{"type":"array","items":{"type":"string"},)J"
    R"J("description":"Commands to inspect, e.g. [\"chat_new\", \"browser_navigate\"]. Omit for the full index."}}})J";

const char CALL_SCHEMA[] =
    R"J({"type":"object","properties":{)J"
    R"J("tool":{"type":"string","description":"Overseer command, e.g. chat_list"},)J"
    R"J("args":{"type":"object","description":"Command arguments (call help to see schemas)"})J"
    R"J(},"required":["tool"]})J";

const char QUERY_DESC_BROWSER[] =
    "Run a read-only Overseer command: chat_list, chat_read, chat_wait, chat_changes, project_list, settings_get, "
    "browser_snapshot, browser_screenshot, browser_console, browser_network, browser_wait. Call help for schemas.";

const char QUERY_DESC_NO_BROWSER[] =
    "Run a read-only Overseer command: chat_list, chat_read, chat_wait, chat_changes, project_list, settings_get. "
    "Call help for schemas.";

const char BROWSER_DESC[] =
    "Drive the embedded browser panel (visible to the user): browser_tabs, browser_navigate, browser_back, "
    "browser_forward, browser_reload, browser_click, browser_type, browser_press, browser_hover, browser_select, "
    "browser_drag, browser_resize. Read-only browser_* commands also work here. Use act for browser_eval.";

const char ACT_DESC_BROWSER[] =
    "Run an Overseer action: chat_new, chat_send, chat_stop, chat_update, chat_delete, chat_rewind, chat_retry, "
    "chat_compact, chat_queue, chat_tasks, chat_changes_revert, chat_changes_show, project_create, project_update, "
    "project_remove, settings_set, open_file, notify, panel_show, browser_eval. Lower-tier commands also work here.";

const char ACT_DESC_NO_BROWSER[] =
    "Run an Overseer action: chat_new, chat_send, chat_stop, chat_update, chat_delete, chat_rewind, chat_retry, "
    "chat_compact, chat_queue, chat_tasks, chat_changes_revert, chat_changes_show, project_create, project_update, "
    "project_remove, settings_set, open_file, notify, panel_show. Lower-tier commands also work here.";

u8 ade_classify(const McpToolDef* cmd, u32 cmd_flags, const JsonDoc*, u32) {
    if (cmd->hints & MCP_TOOL_READONLY) return LGW_QUERY;
    if ((cmd_flags & ADE_TOOLS_BROWSER) && strcmp(cmd->name, "browser_eval") != 0) return LGW_BROWSER;
    return LGW_ACT;
}

}  // namespace

static AdeToolsReg* s_regs;
static LocalGateway s_gw;
static bool s_registered;
static std::atomic<bool> s_stop{ false };
static char s_pipe[160];
static McpPipeHost* s_host;

void ade_mcp_register(AdeToolsReg* r) {
    r->next = s_regs;
    s_regs = r;
}

const char* ade_mcp_pipe_name() { return s_pipe; }
const McpServerCore* ade_mcp_core() { return s_registered ? &s_gw.full_core : nullptr; }
const LocalGateway* ade_mcp_gateway() { return s_registered ? &s_gw : nullptr; }
bool ade_mcp_stopping() { return s_stop.load(); }

void bm_dev_start();        // browser_mcp_dev.cpp: ADE_BROWSER_MCP_SCRIPT runner

static bool assemble(bool browser) {
    LocalGatewayCmd cmds[LGW_CMD_MAX];
    LocalGatewayCmd pass[LGW_PASSTHROUGH_MAX];
    u32 ncmd = 0, npass = 0;
    for (const AdeToolsReg* r = s_regs; r; r = r->next) {
        if ((r->flags & ADE_TOOLS_BROWSER) && !browser) continue;
        for (u32 i = 0; i < r->count; ++i) {
            if (r->flags & ADE_TOOLS_HARNESS_ONLY) {
                if (npass < LGW_PASSTHROUGH_MAX) pass[npass++] = { r->tools[i], r->flags, nullptr };
            } else {
                if (ncmd < LGW_CMD_MAX) cmds[ncmd++] = { r->tools[i], r->flags, nullptr };
            }
        }
    }
    LocalGatewayConf conf = {};
    conf.server_name = "ade";
    conf.server_version = "0.3.0";
    conf.label = "ade";
    conf.instructions = browser ? INSTRUCTIONS_WITH_BROWSER : INSTRUCTIONS_NO_BROWSER;
    conf.help_desc = HELP_DESC;
    conf.help_schema = HELP_SCHEMA;
    conf.caller_method = ADE_MCP_CALLER_METHOD;
    conf.tiers[LGW_QUERY] = {
        "query", browser ? QUERY_DESC_BROWSER : QUERY_DESC_NO_BROWSER,
        browser ? "read-only (chats, projects, settings, browser inspection)" : "read-only (chats, projects, settings)",
        CALL_SCHEMA, MCP_TOOL_READONLY, false
    };
    conf.tiers[LGW_BROWSER] = {
        "browser", BROWSER_DESC,
        "embedded browser panel (navigate, click, type, tabs)", CALL_SCHEMA, 0, true
    };
    conf.tiers[LGW_ACT] = {
        "act", browser ? ACT_DESC_BROWSER : ACT_DESC_NO_BROWSER,
        browser ? "manage chats, projects, settings, UI, browser_eval" : "manage chats, projects, settings, UI",
        CALL_SCHEMA, 0, false
    };
    conf.tier_count = 3;
    conf.classify = ade_classify;
    conf.format_schema = [](const char* j, u32 l, Vec<char>* o) { return json_to_toon_if_smaller(j, l, o, 128); };
    return local_gateway_init(&s_gw, &conf, cmds, ncmd, pass, npass);
}

APP_HOOK(ade_mcp_frame, HOOK_FRAME) {
    if (s_registered || browser_state() == BROWSER_OFF) return;
    McpServerStatus st;
    if (!assemble(browser_state() == BROWSER_READY)) return;
    if (!mcp_hub_add_local("ade", &s_gw.native_core) && !mcp_hub_find_status("ade", &st)) return;    // hub not up yet: next frame
    s_registered = true;
    s_host = ade_pipe_host_start(&s_gw.full_core, s_pipe, sizeof(s_pipe));
    if (s_host) harness_set_local_mcp("ade", s_pipe);      // harness agents reach the tools via --mcp-bridge
    bm_dev_start();
}

APP_HOOK(ade_mcp_shutdown, HOOK_SHUTDOWN) {
    harness_set_local_mcp("ade", nullptr);
    s_stop.store(true);
    mcp_pipe_host_stop(s_host);
    s_host = nullptr;
    s_pipe[0] = 0;
}
