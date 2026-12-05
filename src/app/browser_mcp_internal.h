#pragma once
// Shared pieces of the browser MCP tools (browser_mcp*.cpp). Tool functions run on agent worker / pipe threads:
// they reach the browser only through cdp_call_sync, cdp_events_read and browser_run_on_ui (never the UI thread).
//
// Isolation: an agent uses only tabs of its own project's browser profile (cookies / logins of other projects stay
// out of reach) and opens only what delegate_url_allowed lets it (local files inside its folders); its tabs keep
// that limit for every later navigation (browser_tab_set_access). Unknown callers: ask mode without folders.
#include "app/ade_mcp_internal.h"
#include "app/browser_mcp.h"
#include "app/cef_browser.h"
#include "zc/json.h"
#include "zc/mcp_server.h"

constexpr u32 BM_CDP_TIMEOUT = 10000;           // ms per CDP command
constexpr u32 BM_TEXT_MAX = 32 * 1024;          // console / network / eval output

// One tool call: notices (user navigation, dialogs, new console errors) go before the body.
struct BmCall {
    McpToolResult* out;
    char token[MCP_CALLER_CAP]; // the calling session (mcp_call_ctx)
    u32 tab;                    // resolved tab (0 until bm_resolve_tab)
    bool error;
    u64 start_seq;              // cdp_events_last_seq() when the call began
    char load_error[128];       // main document load failure seen (net::ERR_...), noted once
    Vec<char> notes, body;
    Vec<char> res;              // scratch: last CDP result
};

void bm_begin(BmCall* c, McpToolResult* out);
void bm_end(BmCall* c);         // assembles the result, frees the call
void bm_printf(BmCall* c, const char* fmt, ...);
void bm_notef(BmCall* c, const char* fmt, ...);
bool bm_errorf(BmCall* c, const char* fmt, ...);    // replaces the body, marks the result an error; returns false

// Arguments.
const char* bm_arg_str(const JsonDoc* a, u32 obj, const char* key);        // "" when absent / not a string
bool bm_arg_bool(const JsonDoc* a, u32 obj, const char* key, bool def);
i64 bm_arg_int(const JsonDoc* a, u32 obj, const char* key, i64 def);       // numbers only; def otherwise
bool bm_has(const JsonDoc* a, u32 obj, const char* key);

// CDP on the call's tab. False on error (c->res holds the error object).
bool bm_cdp(BmCall* c, const char* method, const char* params, u32 timeout_ms = BM_CDP_TIMEOUT);
// Error result for a failed CDP command: stale refs get the "take a new snapshot" message.
bool bm_cdp_fail(BmCall* c, const char* what);

// [UI] The calling agent; whether it may use a tab (one of its project's profile; unknown callers: any).
void bm_who(const BmCall* c, AdeCaller* out);
bool bm_tab_usable(const AdeCaller* who, const BrowserTabInfo* t);

// Tab selection among the tabs the caller may use: `tab` argument when given, else the agent's current tab, else
// the tab shown in the panel. create: open a new agent tab when there is no agent tab (navigation). nav: the tool
// leaves the page (navigate / back / forward / reload), so an agent tab showing a page the caller may not open
// doesn't block it; every other tool refuses such a tab. False (error set) when none.
bool bm_resolve_tab(BmCall* c, const JsonDoc* a, u32 obj, bool create, bool nav = false);
// [any] Before navigating c->tab to `url` (normalized): false (error set) when the caller may not open it; else the
// tab's access becomes the caller's (browser_tab_set_access), so the pages it leads to stay within it too.
bool bm_nav_allowed(BmCall* c, const char* url);
bool bm_tab_info(u32 tab, BrowserTabInfo* out);
u32 bm_tab_open(const char* url, BmCall* c);       // new agent tab in the active project, selected in the panel
// The caller's current tab (per session token; unknown callers share one). 0 = none.
void bm_set_current(const char* token, u32 tab);
u32 bm_current(const char* token);

// Waits for the main frame to finish loading after `after_seq` (bounded). expect_nav: a navigation was started,
// so "not loading" right away doesn't count for the first second. Notes failures / dialogs. False on timeout.
bool bm_wait_load(BmCall* c, u64 after_seq, u32 timeout_ms, bool expect_nav);
// After an input action: when it started a navigation, waits for it and notes the new URL.
void bm_settle(BmCall* c, u64 before_seq);
// Accepts a JavaScript dialog the page opened since the last check (they block the page) and notes it. True when
// there was one.
bool bm_check_dialog(BmCall* c);
// Input.dispatchMouseEvent / dispatchKeyEvent that survives a dialog the event opens. False on CDP error (c->res).
bool bm_input(BmCall* c, const char* method, const char* params);
// Page URL + title lines.
void bm_page_header(BmCall* c);

// Per-tab read positions (since_last semantics).
u64 bm_console_seq(u32 tab);
void bm_set_console_seq(u32 tab, u64 seq);
u64 bm_network_seq(u32 tab);
void bm_set_network_seq(u32 tab, u64 seq);

bool bm_stopping();
void bm_sleep(u32 ms);

// Element refs ("e12" from browser_snapshot) → backend node id; describes the node (`<button#save>`) into
// label. False (error set: bad / stale ref) otherwise.
bool bm_ref(BmCall* c, const char* ref, u64* node, char* label, u32 cap);
// Scrolls the node into view and returns the centre of its content box (CSS px, viewport). False when it has no
// box (hidden / zero size): err_hidden tells apart "no box" from CDP failures (then the error is set).
bool bm_node_center(BmCall* c, u64 node, f64* x, f64* y, bool* no_box);
// DOM.resolveNode → objectId (into id). False (error set) on failure.
bool bm_node_object(BmCall* c, u64 node, char* id, u32 cap);
// Runtime.callFunctionOn(functionDeclaration) on the object with optional JSON args array text ("[...]"),
// returnByValue. Result JSON in c->res. False on CDP error / thrown exception (error set).
bool bm_call_on(BmCall* c, const char* object_id, const char* fn, const char* args_json);

// Tool functions (McpToolFn).
void bm_tool_tabs(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_navigate(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_back(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_forward(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_reload(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_snapshot(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_click(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_type(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_press(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_hover(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_select(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_drag(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_wait(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_screenshot(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_console(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_network(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_eval(void*, const JsonDoc*, u32, McpToolResult*);
void bm_tool_resize(void*, const JsonDoc*, u32, McpToolResult*);

// Dev script runner (browser_mcp_dev.cpp): ADE_BROWSER_MCP_SCRIPT, started once the server is registered.
void bm_dev_start();
