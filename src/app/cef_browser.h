#pragma once
// Embedded browser (CEF, off-screen) for the Browser panel and the agent's browser MCP (DESIGN.md §8).
// No CEF types here: callers only see tab ids, UTF-8 strings and raw CDP JSON.
//
// Threading: [UI] = UI thread only. [any] = thread-safe; agent workers use cdp_call_sync / browser_run_on_ui /
// cdp_events_read. Tab ids start at 1 and are never reused within a run (0 = none).
#include "core/vec.h"

constexpr u32 BROWSER_MAX_TABS = 32;

enum BrowserState : u8 {
    BROWSER_OFF,            // before HOOK_INIT
    BROWSER_READY,          // CEF initialized
    BROWSER_UNAVAILABLE,    // runtime files missing / wrong version / init failed (browser_unavailable_reason)
    BROWSER_SHUTDOWN,       // HOOK_SHUTDOWN ran
};
u8 browser_state();                             // [any]
const char* browser_unavailable_reason();       // [UI] "" unless BROWSER_UNAVAILABLE

// ---- tabs [UI] ----------------------------------------------------------------------------------------------

struct BrowserTabInfo {
    u32 id;
    bool agent_owned;           // created by the agent: marked "agent" in the tab strip
    bool loading, can_back, can_forward;
    bool user_navigated;        // the user navigated this agent tab since the agent last checked
    f32 progress;               // 0..1 while loading
    char project_id[65];        // request context (cookies / storage) of the tab; "" = default profile
    char url[2048];             // after a failed navigation: the URL that failed (the error page shows)
    char title[256];
    char load_error[64];        // "ERR_NAME_NOT_RESOLVED", ...: the last main-frame navigation failed; "" = none
};

// Creates a tab (and its browser) navigating to `url` ("" = about:blank; typed-style input is normalized, see
// browser/url_input.h). project_id: cookies / storage are isolated per project (null / "" = default profile).
// Returns the tab id, 0 on failure (browser unavailable, too many tabs, bad project id).
u32 browser_tab_create(const char* url, const char* project_id, bool agent_owned);
bool browser_tab_close(u32 tab);
u32 browser_tab_list(BrowserTabInfo* out, u32 cap);    // open tabs in strip order; returns the count written
bool browser_tab_info(u32 tab, BrowserTabInfo* out);
bool browser_tab_select(u32 tab);                      // shown in the panel (also focuses the panel)
u32 browser_tab_selected();                            // 0 when none
bool browser_navigate(u32 tab, const char* url);       // normalized like the address bar
bool browser_back(u32 tab);
bool browser_forward(u32 tab);
bool browser_reload(u32 tab);
bool browser_stop(u32 tab);
// True once after the user navigated an agent-owned tab (address bar, back / forward, reload, links clicked by the
// user); the agent should re-snapshot. Clears the flag.
bool browser_take_user_navigated(u32 tab);
// What pages an agent tab may load (agent/delegate.h delegate_url_allowed: local files only inside `roots`, no
// browser-internal pages; PermMode `mode` full = anything), enforced on every navigation of the tab, its frames and
// its popups. The browser MCP sets it from the calling agent before it navigates. Agent tabs start with web pages
// only; the user's tabs are not limited (nor navigations the user starts in a tab).
constexpr u32 BROWSER_ACCESS_ROOTS = 8;
bool browser_tab_set_access(u32 tab, u8 mode, const char* const* roots, u32 root_count);
// Clears cookies, HTTP cache and site storage of a project's profile ("" = default profile). Open tabs of that
// project keep running. Storage that can't be removed while CEF runs is deleted at the next start.
bool browser_clear_profile(const char* project_id);
// Size of the panel's view in DIPs (what pages see as the viewport; agent tabs that aren't shown use it too).
void browser_view_size(u32* w, u32* h);

// ---- CDP ------------------------------------------------------------------------------------------------------

// Result of one CDP command: ok → `json` is the "result" object; !ok → the "error" object (or {"message":...}
// for local failures: tab closed, timeout, send failed). Called on the UI thread, exactly once.
typedef void (*CdpResultFn)(void* user, u32 tab, bool ok, const char* json, u32 len);

// [UI] Sends a CDP command (params_json: an object, null / "" = {}). False when it couldn't be sent (fn not called).
bool cdp_call(u32 tab, const char* method, const char* params_json, CdpResultFn fn, void* user);
// [any] Blocking variant for agent workers: marshals to the UI thread and waits. `result` receives the result /
// error JSON (replaced, NUL-terminated). Returns ok. Called on the UI thread it pumps CEF inline until the reply
// (outside CEF callbacks) or fails with "called inside a CEF callback" instead of deadlocking.
bool cdp_call_sync(u32 tab, const char* method, const char* params_json, Vec<char>* result, u32 timeout_ms);

// Events. Every tab has Runtime / Network / Page enabled and keeps a bounded ring (CDP_RING_EVENTS entries, params
// over CDP_EVENT_MAX bytes truncated) of Runtime.consoleAPICalled, Runtime.exceptionThrown, Network.*,
// Page.loadEventFired, Page.frameNavigated, Page.javascriptDialogOpening. Sequence numbers are global and
// increasing.
constexpr u32 CDP_RING_EVENTS = 512;
constexpr u32 CDP_EVENT_MAX = 16 * 1024;

// [any] Appends ring events of `tab` with seq > after_seq whose method starts with `prefix` (null = all) as JSON
// lines {"seq":N,"tab":T,"time":unix_ms,"method":"...","params":{...}} (truncated params: "params":null,
// "truncated":true). Returns the number appended; *last_seq = highest seq seen (unchanged when none).
u32 cdp_events_read(u32 tab, u64 after_seq, const char* prefix, Vec<char>* out, u64* last_seq);
// [any] Current highest event seq (to read only what happens after now).
u64 cdp_events_last_seq();

// [UI] Live subscription to every event (not only the ringed ones) of `tab` (0 = all tabs) whose method starts
// with `prefix` (null = all). Returns an id (0 when the table is full: 32 subscribers).
typedef void (*CdpEventFn)(void* user, u32 tab, const char* method, const char* params, u32 len);
u32 cdp_subscribe(u32 tab, const char* prefix, CdpEventFn fn, void* user);
void cdp_unsubscribe(u32 id);

// ---- UI-thread marshaling [any] --------------------------------------------------------------------------------

// Runs fn(user) on the UI thread and waits for it (inline when already on it). On timeout the call is cancelled if
// it hasn't started (returns false); once started it is waited for (fn must be short). The UI loop runs it even
// while the window is minimized.
bool browser_run_on_ui(void (*fn)(void* user), void* user, u32 timeout_ms);
// Fire and forget: fn(user) runs on the UI thread soon (user must stay valid until then). False when the queue is
// full (256 pending) or the browser is shut down.
bool browser_post_to_ui(void (*fn)(void* user), void* user);
