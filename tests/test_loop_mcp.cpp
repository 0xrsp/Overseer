// Agent loop + MCP hub (mcp/hub.h) with the fake stdio server: tool specs appended after the native ones, calls
// through the hub, permission prompt "mcp: server · tool", allow rules on the full name, image results, plan mode,
// one tool snapshot per session.
#include "test_loop.h"
#include "core/str.h"
#include "mcp/hub.h"
#include "test.h"
#include <windows.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

static bool wait_ready(const char* name) {
    for (u32 t = 0; t < 15000; t += 10) {
        McpServerStatus st = {};
        if (mcp_hub_find_status(name, &st) && st.status == MCP_READY) return true;
        Sleep(10);
    }
    return false;
}

static void push_call_answer(LoopEnv* e, const char* id, const char* name, const char* args, const char* answer) {
    Vec<char> sse = {};
    sse_call(&sse, id, name, args);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    sse_answer(&sse, answer);
    lsrv_push(e->srv, 200, nullptr, sse.data);
    vec_free(&sse);
}

TEST(test_loop_mcp_tools, "loop: MCP tools — specs, permission card, calls, images, rules, plan mode, stable snapshot") {
    LoopEnv e;
    CHECK(lenv_init(&e, "mcp"));
    const char* roots[] = { e.root };
    mcp_hub_init(roots, 1);
    McpServerConf conf = {};
    char exe[1024];
    str_copy(conf.name, sizeof(conf.name), "fake");
    str_copy(conf.command, sizeof(conf.command), test_fake_exe("ade-fake-mcp.exe", exe, sizeof(exe)));
    conf.enabled = true;
    mcp_hub_configure(&conf, 1, e.root, true);
    CHECK(wait_ready("fake"));

    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    Vec<char> body = {}, txt = {};
    // 1. Ask mode: the call asks, with the MCP summary; allowed once it runs through the hub.
    push_call_answer(&e, "toolu_m1", "mcp__fake__echo", "{\"text\":\"hello-mcp\"}", "echoed");
    CHECK(sess_send(s, "echo something", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION, 8000));
    sess_lock_read(s);
    const PermissionAsk* a = sess_permission(s);
    CHECK(a && !strcmp(a->tool, "mcp__fake__echo"));
    CHECKF(a && !strcmp(a->summary, "mcp: fake \xC2\xB7 echo"), "%s", a ? a->summary : "");
    CHECK(a && !strcmp(a->always_rule, "allow mcp__fake__echo"));
    sess_unlock_read(s);
    sess_answer_permission(s, PANS_ALLOW_ONCE, nullptr);
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE);
    CHECK(lsrv_request(e.srv, 0, nullptr, &body) && lcontains(&body, "\"name\":\"mcp__fake__echo\"") && lcontains(&body, "\"name\":\"read\""));
    const char* native = strstr(body.data, "\"name\":\"write\"");
    const char* mcp = strstr(body.data, "\"name\":\"mcp__fake__");
    CHECK(native && mcp && native < mcp);       // MCP tools after the native ones
    lmsg_text(s, 2, &txt);
    CHECK(lcontains(&txt, "hello-mcp"));

    // 2. An allow rule on the full name (glob) skips the prompt; image results become image parts.
    PermRule rule;
    char err[128];
    CHECK(perm_rule_parse("allow mcp__fake__*", &rule, err, sizeof(err)));
    TurnContext ctx = e.ctx;
    ctx.rules = &rule;
    ctx.rule_count = 1;
    push_call_answer(&e, "toolu_m2", "mcp__fake__image", "{}", "saw the image");
    CHECK(sess_send(s, "show an image", nullptr, 0, &ctx));
    CHECK(lwait_done(s, 8000));
    CHECK(lstate(s) == SS_IDLE);
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    const u32 rm = t->msgs.count - 2;
    bool image = false;
    for (u32 i = 0; i < t->msgs.data[rm].part_count; ++i) image |= tr_part(t, rm, i)->kind == PART_IMAGE;
    CHECK(image);
    sess_unlock_read(s);
    body.count = 0;
    CHECK(lsrv_request(e.srv, lsrv_requests(e.srv) - 1, nullptr, &body) && lcontains(&body, "\"type\":\"image\""));

    // 3. A tool added to the server later doesn't change this session's tool list (prompt caching).
    push_call_answer(&e, "toolu_m3", "mcp__fake__grow", "{}", "grown");
    CHECK(sess_send(s, "grow", nullptr, 0, &ctx));
    CHECK(lwait_done(s, 8000));
    bool grown = false;
    for (u32 i = 0; i < 300 && !grown; ++i) {
        McpToolSnapshot* now = mcp_hub_tools();
        for (u32 k = 0; now && k < now->count; ++k) grown |= !strcmp(now->tools[k].name, "mcp__fake__extra");
        mcp_hub_tools_release(now);
        if (!grown) Sleep(10);
    }
    CHECK(grown);
    push_call_answer(&e, "toolu_m4", "mcp__fake__extra", "{}", "tried");
    CHECK(sess_send(s, "use extra", nullptr, 0, &ctx));
    CHECK(lwait_done(s, 8000));
    body.count = 0;
    const u32 n = lsrv_requests(e.srv);
    CHECK(lsrv_request(e.srv, n - 2, nullptr, &body) && !lcontains(&body, "mcp__fake__extra") && lcontains(&body, "mcp__fake__grow"));
    lmsg_text(s, lmsg_count(s) - 2, &txt);
    CHECK(lcontains(&txt, "Unknown tool: mcp__fake__extra"));

    // 4. Plan mode denies MCP calls (they aren't read-only).
    e.st.mode = PERM_PLAN;
    sess_set_settings(s, &e.st);
    push_call_answer(&e, "toolu_m5", "mcp__fake__echo", "{\"text\":\"no\"}", "denied");
    CHECK(sess_send(s, "echo in plan", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s, 8000));
    lmsg_text(s, lmsg_count(s) - 2, &txt);
    CHECK(lcontains(&txt, "Permission denied") && lcontains(&txt, "plan mode"));
    sess_close(s);

    // A new session takes the current snapshot (with the extra tool).
    AgentSession* s2 = sess_create(LOOP_PROJECT, &e.st);
    Vec<char> sse = {};
    sse_answer(&sse, "new session");
    lsrv_push(e.srv, 200, nullptr, sse.data);
    CHECK(sess_send(s2, "hi", nullptr, 0, &e.ctx));
    CHECK(lwait_done(s2, 8000));
    body.count = 0;
    CHECK(lsrv_request(e.srv, lsrv_requests(e.srv) - 1, nullptr, &body) && lcontains(&body, "\"name\":\"mcp__fake__extra\""));
    sess_close(s2);
    mcp_hub_shutdown();
    vec_free(&sse);
    vec_free(&body);
    vec_free(&txt);
    lenv_free(&e);
}
