// Agents managing agent sessions (agent/delegate.h): the authority rule, chat references, transcript excerpts; and
// the caller identity the ade MCP tools rely on (mcp/server.h McpCallCtx, the bridge's ade/caller line).
#include "agent/delegate.h"
#include "agent/perm.h"
#include "agent/tool.h"
#include "config/config.h"
#include "zc/json.h"
#include "zc/str.h"
#include "mcp/bridge.h"
#include "zc/mcp_server.h"
#include "test.h"
#include <string.h>

static DelegateScope scope(u8 mode, const char* const* roots, u32 n, bool scratch = false) {
    DelegateScope s = {};
    s.mode = mode;
    s.roots = roots;
    s.root_count = n;
    s.scratch = scratch;
    return s;
}

TEST(test_delegate_authority, "delegate: started / driven chats never get more authority than the caller") {
    const char* const proj[] = { "C:\\src\\app", "D:\\data" };
    const char* const sub[] = { "C:\\src\\app\\web" };
    const char* const other[] = { "C:\\src\\other" };
    const char* const prefix[] = { "C:\\src\\application" };     // a name prefix is not "inside"
    char why[256];
    // Full mode: anything anywhere.
    DelegateScope c = scope(PERM_FULL, proj, 2);
    DelegateScope t = scope(PERM_FULL, other, 1);
    CHECK(delegate_max_mode(&c, &t) == PERM_FULL && delegate_allowed(&c, &t, why, sizeof(why)) && !why[0]);
    // Auto-edit: auto-edit inside its own folders (and sub-folders, every target root covered), ask elsewhere.
    c = scope(PERM_AUTO_EDIT, proj, 2);
    t = scope(PERM_AUTO_EDIT, sub, 1);
    CHECK(delegate_max_mode(&c, &t) == PERM_AUTO_EDIT && delegate_allowed(&c, &t, why, sizeof(why)));
    const char* const mixed[] = { "C:\\src\\app", "C:\\src\\other" };
    t = scope(PERM_AUTO_EDIT, mixed, 2);
    CHECK(delegate_max_mode(&c, &t) == PERM_ASK && !delegate_allowed(&c, &t, why, sizeof(why)));
    CHECKF(strstr(why, "at most ask"), "why: %s", why);
    t = scope(PERM_AUTO_EDIT, prefix, 1);
    CHECK(delegate_max_mode(&c, &t) == PERM_ASK);
    t = scope(PERM_ASK, other, 1);
    CHECK(delegate_allowed(&c, &t, why, sizeof(why)));
    // A chat's scratch folder counts as reachable; no folders at all (a global default) doesn't.
    t = scope(PERM_AUTO_EDIT, nullptr, 0, true);
    CHECK(delegate_allowed(&c, &t, why, sizeof(why)));
    t = scope(PERM_AUTO_EDIT, nullptr, 0);
    CHECK(delegate_max_mode(&c, &t) == PERM_ASK);
    // Never above the caller's own mode, even in its own folder.
    c = scope(PERM_ASK, proj, 2);
    t = scope(PERM_FULL, proj, 2);
    CHECK(delegate_max_mode(&c, &t) == PERM_ASK && !delegate_allowed(&c, &t, why, sizeof(why)));
    CHECKF(strstr(why, "above your session's own mode (ask)"), "why: %s", why);
    c = scope(PERM_PLAN, proj, 2);
    t = scope(PERM_ASK, proj, 2);
    CHECK(delegate_max_mode(&c, &t) == PERM_PLAN && !delegate_allowed(&c, &t, why, sizeof(why)));
    t.mode = PERM_PLAN;
    CHECK(delegate_allowed(&c, &t, why, sizeof(why)));
    // A bad mode value counts as plan.
    c = scope(200, proj, 2);
    CHECK(delegate_max_mode(&c, &t) == PERM_PLAN);
}

TEST(test_delegate_default_rules, "delegate: default rules let mcp__ade__browser run, read-only gateway tools follow hints, act follows mode") {
    static Config c;
    config_defaults(&c);
    PermRule rules[CONFIG_RULE_MAX];
    u32 n = 0;
    char err[128], why[256];
    for (u32 i = 0; i < c.rule_count; ++i)
        if (perm_rule_parse(c.rules[i], &rules[n], err, sizeof(err))) ++n;
    CHECK(n == c.rule_count);
    PermPolicy p = {};
    p.mode = PERM_ASK;
    p.rules = rules;
    p.rule_count = n;
    p.root = "C:\\src\\app";
    PermRequest r = {};
    r.flags = TOOL_EXEC | TOOL_NETWORK;         // how the loop sees non-read-only MCP tools
    r.tool = "mcp__ade__browser";
    CHECKF(perm_check(&p, &r, why, sizeof(why)) == PA_ALLOW, "browser: %s", why);
    r.tool = "mcp__ade__act";
    CHECKF(perm_check(&p, &r, why, sizeof(why)) == PA_ASK, "act: %s", why);
    // Read-only gateway tools (help, query) carry MCP_TOOL_READONLY -> TOOL_READONLY in loop_tools.cpp.
    r.flags = TOOL_READONLY;
    r.tool = "mcp__ade__query";
    CHECKF(perm_check(&p, &r, why, sizeof(why)) == PA_ALLOW, "query: %s", why);
    r.tool = "mcp__ade__help";
    CHECKF(perm_check(&p, &r, why, sizeof(why)) == PA_ALLOW, "help: %s", why);
    p.mode = PERM_FULL;
    r.flags = TOOL_EXEC | TOOL_NETWORK;
    r.tool = "mcp__ade__act";
    CHECK(perm_check(&p, &r, why, sizeof(why)) == PA_ALLOW);
}

TEST(test_delegate_refs, "delegate: chat references") {
    char p[24], id[40];
    CHECK(delegate_parse_ref("chats/20261204-153012-a1b2c3", p, sizeof(p), id, sizeof(id)) && !strcmp(p, "chats") && !strcmp(id, "20261204-153012-a1b2c3"));
    CHECK(delegate_parse_ref(" 0123456789abcdef/x-1 ", p, sizeof(p), id, sizeof(id)) && !strcmp(p, "0123456789abcdef") && !strcmp(id, "x-1"));
    CHECK(delegate_parse_ref("20261204-153012-a1b2c3", p, sizeof(p), id, sizeof(id)) && !p[0] && !strcmp(id, "20261204-153012-a1b2c3"));
    CHECK(!delegate_parse_ref("", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("chats/", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("/abc", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("chats/../x", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("chats/.hidden", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("a/b/c", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("chats/a b", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("chats\\x", p, sizeof(p), id, sizeof(id)));
    CHECK(!delegate_parse_ref("chats/0123456789012345678901234567890123456789", p, sizeof(p), id, sizeof(id)));    // > id_cap
    CHECK(!delegate_parse_ref(nullptr, p, sizeof(p), id, sizeof(id)));
}

static const char* cstr(Vec<char>* v) {
    buf_append(v, "", 1);
    --v->count;
    return v->data;
}

TEST(test_delegate_text, "delegate: last reply and transcript excerpt") {
    Transcript t = {};
    u32 m = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, m, "first task");
    m = tr_add_msg(&t, ROLE_ASSISTANT);
    tr_add_text(&t, m, "old answer");
    m = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, m, "fix the bug");
    m = tr_add_msg(&t, ROLE_ASSISTANT);
    tr_add_part(&t, m, PART_THINKING)->text = tr_str(&t, "secret thoughts");
    tr_add_text(&t, m, "Looking.");
    tr_add_tool_call(&t, m, "c1", "shell", "{\"command\":\"npm test\"}");
    m = tr_add_msg(&t, ROLE_USER);       // tool results ride in a user message: not "the last user message"
    tr_add_tool_result(&t, m, "c1", "all green", 9, false);
    tr_add_tool_result(&t, m, "c2", "boom\nline 2", 12, true);
    m = tr_add_msg(&t, ROLE_ASSISTANT);
    tr_add_text(&t, m, "Fixed: the off-by-one in pager.ts.");

    Vec<char> out = {};
    delegate_last_reply(&t, 1000, &out);
    CHECKF(!strcmp(cstr(&out), "Looking.\n\nFixed: the off-by-one in pager.ts."), "reply: %s", out.data);
    out.count = 0;
    delegate_last_reply(&t, 10, &out);
    CHECKF(str_starts_with(cstr(&out), "Looking.\n\n...") && strstr(out.data, "[reply cut at 10 of 44 characters"), "cut: %s", out.data);

    out.count = 0;
    delegate_excerpt(&t, 4, 100000, &out);
    const char* e = cstr(&out);
    CHECKF(str_starts_with(e, "[2 earlier messages not shown]\n\n[user]\nfix the bug\n"), "excerpt: %s", e);
    CHECK(!strstr(e, "secret thoughts") && !strstr(e, "old answer"));
    CHECK(strstr(e, "> tool shell {\"command\":\"npm test\"}\n"));
    CHECK(strstr(e, "< result (9 chars): all green\n") && strstr(e, "< error: boom line 2\n"));
    CHECK(strstr(e, "[assistant]\nFixed: the off-by-one in pager.ts.\n"));
    // Over budget: the newest part kept, from a line start.
    out.count = 0;
    delegate_excerpt(&t, 100, 60, &out);
    e = cstr(&out);
    CHECKF(str_starts_with(e, "[... ") && strstr(e, "Fixed: the off-by-one") && !strstr(e, "first task"), "short: %s", e);

    // No assistant reply yet / empty transcript.
    Transcript u = {};
    out.count = 0;
    delegate_last_reply(&u, 100, &out);
    delegate_excerpt(&u, 5, 100, &out);
    CHECK(out.count == 0);
    m = tr_add_msg(&u, ROLE_USER);
    tr_add_text(&u, m, "hi");
    delegate_last_reply(&u, 100, &out);
    CHECK(out.count == 0);
    // UTF-8 never cut inside a character.
    m = tr_add_msg(&u, ROLE_ASSISTANT);
    tr_add_text(&u, m, "\xC3\xA9\xC3\xA9\xC3\xA9");
    out.count = 0;
    delegate_last_reply(&u, 3, &out);
    CHECKF(str_starts_with(cstr(&out), "\xC3\xA9..."), "utf8: %s", out.data);
    vec_free(&out);
    tr_free(&t);
    tr_free(&u);
}

// ---- caller identity --------------------------------------------------------------------------------------

namespace {
char s_seen[MCP_CALLER_CAP];
void tool_who(void*, const JsonDoc*, u32, McpToolResult* out) {
    const McpCallCtx c = mcp_call_ctx();
    strncpy_s(s_seen, c.caller, _TRUNCATE);
    mcp_result_printf(out, "caller=%s", c.caller);
}
const McpToolDef WHO[] = { { "who", "Caller", nullptr, tool_who, 0 } };
const McpServerCore WHO_CORE = { "who", "1", nullptr, WHO, 1, nullptr, nullptr, 0, ADE_MCP_CALLER_METHOD };

void handle(McpServerSession* s, const char* msg) {
    Vec<char> out = {};
    mcp_server_handle(&WHO_CORE, s, msg, (u32)strlen(msg), &out);
    vec_free(&out);
}
}  // namespace

TEST(test_mcp_caller, "mcp: caller identity (ade/caller notification, thread context, bridge flag)") {
    CHECK(mcp_caller_token_ok("0123456789abcdef") && !mcp_caller_token_ok("") && !mcp_caller_token_ok("ABC") && !mcp_caller_token_ok("12 3"));
    char long_tok[80];
    memset(long_tok, 'a', 65);
    long_tok[65] = 0;
    CHECK(!mcp_caller_token_ok(long_tok) && mcp_caller_token_ok(long_tok + 1));

    const char* call = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"who\",\"_meta\":"
                       "{\"io.modelcontextprotocol/protocolVersion\":\"2026-07-28\"}}}";
    McpServerSession s = {};
    handle(&s, call);
    CHECK(!s_seen[0]);                                          // no caller yet
    handle(&s, "{\"jsonrpc\":\"2.0\",\"method\":\"ade/caller\",\"params\":{\"token\":\"BAD!\"}}");
    CHECK(!s.caller[0]);                                        // malformed: ignored
    handle(&s, "{\"jsonrpc\":\"2.0\",\"method\":\"ade/caller\",\"params\":{\"token\":\"00ff\"}}");
    handle(&s, "{\"jsonrpc\":\"2.0\",\"method\":\"ade/caller\",\"params\":{\"token\":\"beef\"}}");     // the first one wins
    CHECK(!strcmp(s.caller, "00ff"));
    handle(&s, call);
    CHECK(!strcmp(s_seen, "00ff"));
    CHECK(!mcp_call_ctx().caller[0]);                           // restored after the call

    // In-process callers set the context around their calls; the session's caller overrides it for pipe calls.
    const volatile bool cancel = false;
    const McpCallCtx ctx = { "cafe", &cancel };
    mcp_call_ctx_set(&ctx);
    McpToolResult r = {};
    mcp_server_call(&WHO_CORE, "who", "{}", 2, &r);
    CHECK(!strcmp(s_seen, "cafe") && mcp_call_ctx().cancel == &cancel);
    mcp_result_free(&r);
    handle(&s, call);
    CHECK(!strcmp(s_seen, "00ff") && !strcmp(mcp_call_ctx().caller, "cafe"));
    mcp_call_ctx_set(nullptr);
    CHECK(!mcp_call_ctx().caller[0] && !mcp_call_ctx().cancel);

    // Bridge: --mcp-caller → the notification line; bad tokens refused; absent → no line.
    char line[160];
    wchar_t a0[] = L"ade.exe", a1[] = L"--mcp-bridge", a2[] = L"\\\\.\\pipe\\x", a3[] = L"--mcp-caller", a4[] = L"0a1b";
    wchar_t* argv[] = { a0, a1, a2, a3, a4 };
    CHECK(mcp_bridge_caller_line(5, argv, line, sizeof(line)));
    CHECKF(!strcmp(line, "{\"jsonrpc\":\"2.0\",\"method\":\"ade/caller\",\"params\":{\"token\":\"0a1b\"}}\n"), "line: %s", line);
    CHECK(mcp_bridge_caller_line(3, argv, line, sizeof(line)) && !line[0]);
    wchar_t bad[] = L"0A1B";
    argv[4] = bad;
    CHECK(!mcp_bridge_caller_line(5, argv, line, sizeof(line)));
    wchar_t uni[] = L"0a\x00e9";
    argv[4] = uni;
    CHECK(!mcp_bridge_caller_line(5, argv, line, sizeof(line)));
}
