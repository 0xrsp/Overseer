// Agent loop + in-process MCP server hints (mcp/server.h): read-only tools follow the read-only defaults (run in plan
// and ask mode), MCP_TOOL_EDITS tools the file-edit defaults (ask in ask mode, run in auto-edit, denied in plan), other
// tools ask. Configured servers' annotations are not trusted (test_loop_mcp.cpp step 4).
#include "test_loop.h"
#include "mcp/hub.h"
#include "zc/mcp_server.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {

void tool_say(void*, const JsonDoc*, u32, McpToolResult* out) { mcp_result_printf(out, "said"); }

const McpToolDef TOOLS[] = {
    { "look", "Reads", R"({"type":"object"})", tool_say, MCP_TOOL_READONLY },
    { "note", "Edits its own data", R"({"type":"object"})", tool_say, MCP_TOOL_EDITS },
    { "run", "Anything", R"({"type":"object"})", tool_say, 0 },
};
const McpServerCore CORE = { "hinted", "0.1.0", nullptr, TOOLS, 3, nullptr };

void push_call_answer(LoopEnv* e, const char* id, const char* name, const char* answer) {
    Vec<char> sse = {};
    sse_call(&sse, id, name, "{}");
    lsrv_push(e->srv, 200, nullptr, sse.data);
    sse_answer(&sse, answer);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    vec_free(&sse);
}

// Runs one call in `mode`: 'r' ran without a prompt, 'a' asked (then denied by us), 'd' denied by the mode.
char outcome(LoopEnv* e, AgentSession* s, u8 mode, const char* tool) {
    static u32 n;
    char id[32];
    snprintf(id, sizeof(id), "toolu_h%u", ++n);
    e->st.mode = mode;
    sess_set_settings(s, &e->st);
    push_call_answer(e, id, tool, "ok");
    if (!sess_send(s, "go", nullptr, 0, &e->ctx)) return '?';
    char r = 0;
    for (u32 t = 0; t < 8000 && !r; t += 5) {
        const u8 st = lstate(s);
        if (st == SS_PERMISSION) {
            sess_answer_permission(s, PANS_DENY, nullptr);
            r = 'a';
        } else if (st == SS_IDLE || st == SS_ERROR) {
            break;
        }
        Sleep(5);
    }
    if (!lwait_done(s, 8000)) return '?';
    if (r) return r;
    Vec<char> txt = {};
    lmsg_text(s, lmsg_count(s) - 2, &txt);
    r = lcontains(&txt, "said") ? 'r' : lcontains(&txt, "Permission denied") ? 'd' : '?';
    vec_free(&txt);
    return r;
}

}  // namespace

TEST(test_loop_mcp_hints, "loop: in-process MCP tool hints pick the permission defaults (read-only, edits, exec)") {
    LoopEnv e;
    CHECK(lenv_init(&e, "mcp-hints"));
    const char* roots[] = { e.root };
    mcp_hub_init(roots, 1);
    CHECK(mcp_hub_add_local("hinted", &CORE));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    struct Row {
        u8 mode;
        const char* tool;
        char want;
    };
    const Row rows[] = {
        { PERM_PLAN, "mcp__hinted__look", 'r' },
        { PERM_PLAN, "mcp__hinted__note", 'd' },
        { PERM_ASK, "mcp__hinted__look", 'r' },
        { PERM_ASK, "mcp__hinted__note", 'a' },
        { PERM_ASK, "mcp__hinted__run", 'a' },
        { PERM_AUTO_EDIT, "mcp__hinted__note", 'r' },
        { PERM_AUTO_EDIT, "mcp__hinted__run", 'a' },
        { PERM_FULL, "mcp__hinted__run", 'r' },
    };
    for (const Row& r : rows) {
        const char got = outcome(&e, s, r.mode, r.tool);
        CHECKF(got == r.want, "%s in %s: got '%c', want '%c'", r.tool, perm_mode_name(r.mode), got, r.want);
    }
    sess_close(s);
    mcp_hub_shutdown();
    lenv_free(&e);
}
