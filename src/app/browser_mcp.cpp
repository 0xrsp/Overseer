// Browser tools of the "ade" MCP server (app/ade_mcp.h): tool table and the helpers every tool shares.
#include "app/browser_mcp_internal.h"
#include "app/ade_mcp.h"
#include "app/panel.h"
#include "app/state.h"
#include "browser/ax_snapshot.h"
#include "browser/cdp_events.h"
#include "browser/cdp_results.h"
#include "browser/url_input.h"
#include "core/str.h"
#include "core/timer.h"
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>

// ---- tool table -------------------------------------------------------------------------------------------

#define TAB_PROP "\"tab\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"Tab id from browser_tabs (default: your current tab)\"}"
#define REF_DESC "Element ref from browser_snapshot, e.g. e12"

static const McpToolDef TOOLS[] = {
    { "browser_tabs",
      "List, open, close or switch tabs of the browser panel (shared with the user, who sees every page you open). "
      "list: every tab with id, URL and title, * marks your current tab. new: opens an agent tab (at url if given) and "
      "makes it current. select: makes a tab current and shows it. close: closes one of your agent tabs. The other "
      "browser_* tools act on your current tab unless given `tab`.",
      "{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"new\",\"close\",\"select\"]},"
      "\"url\":{\"type\":\"string\",\"description\":\"new: page to open\"},"
      "\"tab\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"close / select: tab id from list\"}},"
      "\"required\":[\"action\"],\"additionalProperties\":false}",
      bm_tool_tabs, 0 },
    { "browser_navigate",
      "Open a URL in your current browser tab (opens an agent tab when you have none) and wait for it to load (up to "
      "30 s). Takes http(s) URLs, localhost:port, file paths and file:// URLs inside your project folders. Returns the "
      "final URL and title; read the page with browser_snapshot.",
      "{\"type\":\"object\",\"properties\":{\"url\":{\"type\":\"string\",\"minLength\":1}," TAB_PROP "},"
      "\"required\":[\"url\"],\"additionalProperties\":false}",
      bm_tool_navigate, MCP_TOOL_OPEN_WORLD },
    { "browser_back", "Go back one page in the tab's history and wait for it to load.",
      "{\"type\":\"object\",\"properties\":{" TAB_PROP "},\"additionalProperties\":false}", bm_tool_back, 0 },
    { "browser_forward", "Go forward one page in the tab's history and wait for it to load.",
      "{\"type\":\"object\",\"properties\":{" TAB_PROP "},\"additionalProperties\":false}", bm_tool_forward, 0 },
    { "browser_reload", "Reload the page (e.g. after changing its code) and wait for it to load.",
      "{\"type\":\"object\",\"properties\":{" TAB_PROP "},\"additionalProperties\":false}", bm_tool_reload, 0 },
    { "browser_snapshot",
      "Accessibility snapshot of the page as an indented text tree (role, name, state, value per element) with refs "
      "like [ref=e12] for browser_click / type / press / hover / select / drag / screenshot / eval. Read pages with "
      "this rather than screenshots. Refs stay valid until the page navigates or re-renders the element: take a new "
      "snapshot after changes. Iframe contents are not included.",
      "{\"type\":\"object\",\"properties\":{" TAB_PROP ","
      "\"max_chars\":{\"type\":\"integer\",\"minimum\":2000,\"maximum\":200000,\"description\":\"Output budget (default 48000)\"}},"
      "\"additionalProperties\":false}",
      bm_tool_snapshot, MCP_TOOL_READONLY },
    { "browser_click",
      "Click an element by ref: scrolls it into view and clicks the centre of it like a user would (mouse events). "
      "Waits for a page load the click starts.",
      "{\"type\":\"object\",\"properties\":{\"ref\":{\"type\":\"string\",\"description\":\"" REF_DESC "\"},"
      "\"button\":{\"type\":\"string\",\"enum\":[\"left\",\"right\",\"middle\"]},\"double\":{\"type\":\"boolean\",\"description\":\"Double-click\"}," TAB_PROP "},"
      "\"required\":[\"ref\"],\"additionalProperties\":false}",
      bm_tool_click, 0 },
    { "browser_type",
      "Type text into an input, textarea or contenteditable element by ref. Replaces the current value unless "
      "clear=false (then appends). submit=true presses Enter afterwards. Returns the field's new value.",
      "{\"type\":\"object\",\"properties\":{\"ref\":{\"type\":\"string\",\"description\":\"" REF_DESC "\"},"
      "\"text\":{\"type\":\"string\"},\"submit\":{\"type\":\"boolean\"},\"clear\":{\"type\":\"boolean\",\"description\":\"Replace the current value (default true)\"}," TAB_PROP "},"
      "\"required\":[\"ref\",\"text\"],\"additionalProperties\":false}",
      bm_tool_type, 0 },
    { "browser_press",
      "Press a key or key combination: Enter, Tab, Shift+Tab, Escape, Backspace, Delete, Space, ArrowUp/Down/Left/Right, "
      "Home, End, PageUp, PageDown, F1-F12, Ctrl+A, Ctrl+Shift+ArrowLeft, single characters. With ref the element is "
      "focused first, otherwise the key goes to the focused element.",
      "{\"type\":\"object\",\"properties\":{\"key\":{\"type\":\"string\",\"minLength\":1},\"ref\":{\"type\":\"string\",\"description\":\"" REF_DESC "\"}," TAB_PROP "},"
      "\"required\":[\"key\"],\"additionalProperties\":false}",
      bm_tool_press, 0 },
    { "browser_hover", "Move the mouse over an element by ref (menus, tooltips, hover styles).",
      "{\"type\":\"object\",\"properties\":{\"ref\":{\"type\":\"string\",\"description\":\"" REF_DESC "\"}," TAB_PROP "},"
      "\"required\":[\"ref\"],\"additionalProperties\":false}",
      bm_tool_hover, 0 },
    { "browser_select",
      "Choose option(s) of a native <select> element by ref; each value matches an option's value or its visible "
      "label. Custom dropdowns: click them instead.",
      "{\"type\":\"object\",\"properties\":{\"ref\":{\"type\":\"string\",\"description\":\"" REF_DESC "\"},"
      "\"values\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"minItems\":1,\"maxItems\":50}," TAB_PROP "},"
      "\"required\":[\"ref\",\"values\"],\"additionalProperties\":false}",
      bm_tool_select, 0 },
    { "browser_drag",
      "Drag with the mouse from one element to another (press, move, release). Works for mouse / pointer event based "
      "dragging (sliders, sortable lists); native HTML5 drag and drop is not supported.",
      "{\"type\":\"object\",\"properties\":{\"from_ref\":{\"type\":\"string\"},\"to_ref\":{\"type\":\"string\"}," TAB_PROP "},"
      "\"required\":[\"from_ref\",\"to_ref\"],\"additionalProperties\":false}",
      bm_tool_drag, 0 },
    { "browser_wait",
      "Wait until every given condition holds: `text` appears on the page, `gone_text` disappears, an element matching "
      "the CSS `selector` is visible, `network_idle` (no request in flight for 0.5 s). Gives up after `ms` (default "
      "10000, max 30000). With no condition it just waits `ms`. Use after actions that load data instead of sleeping.",
      "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"},\"gone_text\":{\"type\":\"string\"},"
      "\"selector\":{\"type\":\"string\"},\"network_idle\":{\"type\":\"boolean\"},"
      "\"ms\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":30000}," TAB_PROP "},\"additionalProperties\":false}",
      bm_tool_wait, MCP_TOOL_READONLY },
    { "browser_screenshot",
      "PNG screenshot of the visible viewport, the whole page (full_page) or one element (ref). Large captures are "
      "scaled down (longest side 1568 px). For visual checks (layout, overlap, colors, images); read text with "
      "browser_snapshot.",
      "{\"type\":\"object\",\"properties\":{\"ref\":{\"type\":\"string\",\"description\":\"" REF_DESC " (element only)\"},"
      "\"full_page\":{\"type\":\"boolean\"}," TAB_PROP "},\"additionalProperties\":false}",
      bm_tool_screenshot, MCP_TOOL_READONLY },
    { "browser_console",
      "Console messages and uncaught exceptions of the page. By default only what was logged since your last "
      "browser_console call on this tab (since_last=false: everything still buffered). level: error, warning, info "
      "(default) or debug; lower levels are counted, not shown.",
      "{\"type\":\"object\",\"properties\":{\"since_last\":{\"type\":\"boolean\"},"
      "\"level\":{\"type\":\"string\",\"enum\":[\"error\",\"warning\",\"info\",\"debug\"]}," TAB_PROP "},\"additionalProperties\":false}",
      bm_tool_console, MCP_TOOL_READONLY },
    { "browser_network",
      "Requests of the page: method, status, URL, type, size, and failures with their error (404, 500, "
      "net::ERR_CONNECTION_REFUSED, CORS, blocked). By default only requests started since your last browser_network "
      "call on this tab. failed_only: just failures (status >= 400 or network errors).",
      "{\"type\":\"object\",\"properties\":{\"failed_only\":{\"type\":\"boolean\"},\"since_last\":{\"type\":\"boolean\"}," TAB_PROP "},"
      "\"additionalProperties\":false}",
      bm_tool_network, MCP_TOOL_READONLY },
    { "browser_eval",
      "Run JavaScript in the page and return the result (JSON, promises awaited, at most 32 KB). Without ref "
      "`expression` is an expression: `document.title`, `(() => { ... })()`. With ref it must be a function that "
      "receives the element: `el => el.getBoundingClientRect().toJSON()`. Use it to inspect state; interact with the "
      "other tools.",
      "{\"type\":\"object\",\"properties\":{\"expression\":{\"type\":\"string\",\"minLength\":1},"
      "\"ref\":{\"type\":\"string\",\"description\":\"" REF_DESC "\"}," TAB_PROP "},"
      "\"required\":[\"expression\"],\"additionalProperties\":false}",
      bm_tool_eval, 0 },
    { "browser_resize",
      "Set the page viewport size in CSS pixels to check responsive layouts (e.g. 375x812 phone, 768x1024 tablet, "
      "1440x900 desktop). width=0 and height=0 go back to the browser panel's size. mobile=true also emulates a phone "
      "(meta viewport, touch).",
      "{\"type\":\"object\",\"properties\":{\"width\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":3840},"
      "\"height\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":4320},\"mobile\":{\"type\":\"boolean\"}," TAB_PROP "},"
      "\"required\":[\"width\",\"height\"],\"additionalProperties\":false}",
      bm_tool_resize, 0 },
};

ADE_MCP_TOOLS(browser, TOOLS, ADE_TOOLS_BROWSER,
              "browser_* drive the embedded browser panel, which the user sees. Loop: browser_navigate -> "
              "browser_snapshot -> act by ref (browser_click / browser_type / ...) -> browser_snapshot; check "
              "browser_console and browser_network for errors; browser_screenshot for visual checks.")

// ---- state ------------------------------------------------------------------------------------------------

namespace {
struct TabState {
    u32 tab;
    u64 console_seq, network_seq, dialog_seq;
    u64 hinted_seq;             // console errors up to here were already mentioned in a result
    u64 used;                   // LRU stamp
};
struct Current {                // a caller's current tab
    char token[MCP_CALLER_CAP]; // "" = unknown callers (they share one)
    u32 tab;
    u64 used;
};
constexpr u32 CURRENT_MAX = 32;
}  // namespace

static SRWLOCK s_lock = SRWLOCK_INIT;           // guards the table + current tab
static SRWLOCK s_call_lock = SRWLOCK_INIT;      // one browser tool call at a time (input sequences don't interleave)
static TabState s_tabs[BROWSER_MAX_TABS];
static u64 s_stamp;
static Current s_current[CURRENT_MAX];
bool bm_stopping() { return ade_mcp_stopping(); }
void bm_sleep(u32 ms) { Sleep(ms); }

static TabState* tab_state(u32 tab) {     // under s_lock (exclusive)
    TabState* lru = &s_tabs[0];
    for (TabState& t : s_tabs) {
        if (t.tab == tab) {
            t.used = ++s_stamp;
            return &t;
        }
        if (t.used < lru->used) lru = &t;
    }
    *lru = {};
    lru->tab = tab;
    lru->used = ++s_stamp;
    return lru;
}

static u64 get_seq(u32 tab, int which) {
    AcquireSRWLockExclusive(&s_lock);
    const TabState* t = tab_state(tab);
    const u64 v = which == 0 ? t->console_seq : which == 1 ? t->network_seq : which == 2 ? t->dialog_seq : t->hinted_seq;
    ReleaseSRWLockExclusive(&s_lock);
    return v;
}

static void set_seq(u32 tab, int which, u64 v) {
    AcquireSRWLockExclusive(&s_lock);
    TabState* t = tab_state(tab);
    (which == 0 ? t->console_seq : which == 1 ? t->network_seq : which == 2 ? t->dialog_seq : t->hinted_seq) = v;
    ReleaseSRWLockExclusive(&s_lock);
}

u64 bm_console_seq(u32 tab) { return get_seq(tab, 0); }
void bm_set_console_seq(u32 tab, u64 seq) { set_seq(tab, 0, seq); }
u64 bm_network_seq(u32 tab) { return get_seq(tab, 1); }
void bm_set_network_seq(u32 tab, u64 seq) { set_seq(tab, 1, seq); }

void bm_set_current(const char* token, u32 tab) {
    AcquireSRWLockExclusive(&s_lock);
    Current* slot = &s_current[0];
    for (Current& c : s_current) {
        if (!strcmp(c.token, token) && (c.used || !token[0])) {
            slot = &c;
            break;
        }
        if (c.used < slot->used) slot = &c;
    }
    str_copy(slot->token, sizeof(slot->token), token);
    slot->tab = tab;
    slot->used = ++s_stamp;
    ReleaseSRWLockExclusive(&s_lock);
}

u32 bm_current(const char* token) {
    AcquireSRWLockShared(&s_lock);
    u32 t = 0;
    for (const Current& c : s_current)
        if (c.used && !strcmp(c.token, token)) t = c.tab;
    ReleaseSRWLockShared(&s_lock);
    return t;
}

// ---- call / result ----------------------------------------------------------------------------------------

void bm_begin(BmCall* c, McpToolResult* out) {
    *c = {};
    c->out = out;
    str_copy(c->token, sizeof(c->token), mcp_call_ctx().caller);
    c->start_seq = cdp_events_last_seq();
    AcquireSRWLockExclusive(&s_call_lock);
}

static void vprintf_to(Vec<char>* v, const char* fmt, va_list ap) {
    char buf[2048];
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n > 0) buf_append(v, buf, (u32)n < sizeof(buf) ? (u32)n : (u32)sizeof(buf) - 1);
}

void bm_printf(BmCall* c, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf_to(&c->body, fmt, ap);
    va_end(ap);
}

void bm_notef(BmCall* c, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf_to(&c->notes, fmt, ap);
    va_end(ap);
    buf_append(&c->notes, "\n", 1);
}

bool bm_errorf(BmCall* c, const char* fmt, ...) {
    c->body.count = 0;
    va_list ap;
    va_start(ap, fmt);
    vprintf_to(&c->body, fmt, ap);
    va_end(ap);
    c->error = true;
    return false;
}

// Console errors the agent hasn't read or been told about: a hint (each error once); the read position stays.
static void note_console_errors(BmCall* c) {
    if (!c->tab) return;
    const u64 seen = bm_console_seq(c->tab), hinted = get_seq(c->tab, 3);
    const u64 after = seen > hinted ? seen : hinted;
    Vec<char> ev = {}, lines = {};
    u64 last = 0;
    cdp_events_read(c->tab, 0, nullptr, &ev, &last);        // whole ring incl. Log.entryAdded; replays recognized
    ConsoleSummary sum = {};
    console_collect(ev.data, ev.count, after, CON_ERROR, 0, &lines, &sum);
    if (sum.errors) {
        bm_notef(c, "[%u new console error%s: see browser_console]", sum.errors, sum.errors == 1 ? "" : "s");
        set_seq(c->tab, 3, sum.last_seq);
    }
    vec_free(&ev);
    vec_free(&lines);
}

void bm_end(BmCall* c) {
    if (c->tab && !bm_stopping()) {
        bm_check_dialog(c);
        note_console_errors(c);
    }
    Vec<char> text = {};
    if (c->notes.count) buf_append(&text, c->notes.data, c->notes.count);
    if (c->notes.count && c->body.count) buf_append(&text, "\n", 1);
    buf_append(&text, c->body.data, c->body.count);
    if (!text.count) buf_append(&text, "Done.", 5);
    buf_append(&text, "", 1);
    if (c->error) mcp_result_error(c->out, "%s", text.data);
    else mcp_result_text(c->out, text.data, text.count - 1);
    vec_free(&text);
    vec_free(&c->notes);
    vec_free(&c->body);
    vec_free(&c->res);
    ReleaseSRWLockExclusive(&s_call_lock);
}

// ---- arguments --------------------------------------------------------------------------------------------

const char* bm_arg_str(const JsonDoc* a, u32 obj, const char* key) {
    const u32 n = json_get(a, obj, key);
    return json_kind(a, n) == JSON_STRING ? json_str(a, n) : "";
}

bool bm_arg_bool(const JsonDoc* a, u32 obj, const char* key, bool def) {
    bool v = def;
    return json_bool(a, json_get(a, obj, key), &v) ? v : def;
}

i64 bm_arg_int(const JsonDoc* a, u32 obj, const char* key, i64 def) {
    const JsonNode* n = json_node(a, json_get(a, obj, key));
    if (!n || n->kind != JSON_NUMBER || n->num != n->num || n->num > 9.0e15 || n->num < -9.0e15) return def;
    return (i64)n->num;
}

bool bm_has(const JsonDoc* a, u32 obj, const char* key) { return json_get(a, obj, key) != JSON_NONE; }

// ---- CDP --------------------------------------------------------------------------------------------------

bool bm_cdp(BmCall* c, const char* method, const char* params, u32 timeout_ms) {
    if (bm_stopping()) {
        c->res.count = 0;
        buf_printf(&c->res, "{\"message\":\"the app is shutting down\"}");
        buf_append(&c->res, "", 1);
        --c->res.count;
        return false;
    }
    return cdp_call_sync(c->tab, method, params, &c->res, timeout_ms);
}

bool bm_cdp_fail(BmCall* c, const char* what) {
    char msg[512];
    bool stale = false;
    cdp_error_text(c->res.data ? c->res.data : "{}", c->res.data ? c->res.count : 2, msg, sizeof(msg), &stale);
    if (stale)
        return bm_errorf(c, "%s: the element ref is stale (the page navigated or re-rendered since your snapshot). "
                            "Take a new browser_snapshot and use its refs.", what);
    if (!strcmp(msg, "timeout"))
        return bm_errorf(c, "%s: the page did not answer within %u s (busy script or blocked by a dialog?).", what, BM_CDP_TIMEOUT / 1000);
    return bm_errorf(c, "%s failed: %s", what, msg);
}

// ---- tabs -------------------------------------------------------------------------------------------------

namespace {
struct InfoReq {
    u32 tab;
    bool ok;
    BrowserTabInfo info;
};
struct OpenReq {
    const BmCall* call;
    const char* url;
    u32 id;
    char why[256];              // the caller may not open url
};
struct ResolveReq {
    const BmCall* call;
    u32 want;                   // tab argument (0 = none)
    u32 current;
    bool create, nav;
    u32 tab;                    // result
    bool user_tab;              // fell back to the panel's tab
    bool user_navigated;
    bool foreign;               // `want` is another project's tab
    char why[256];              // the tab shows a page the caller may not open
    BrowserTabInfo info;
};
struct NavReq {
    const BmCall* call;
    const char* url;
    bool ok;
    char why[256];
};
}  // namespace

bool bm_tab_info(u32 tab, BrowserTabInfo* out) {
    InfoReq* r = (InfoReq*)calloc(1, sizeof(InfoReq));
    if (!r) return false;
    r->tab = tab;
    const bool ran = browser_run_on_ui([](void* u) {
        InfoReq* q = (InfoReq*)u;
        q->ok = browser_tab_info(q->tab, &q->info);
    }, r, 5000);
    const bool ok = ran && r->ok;
    if (ok) *out = r->info;
    free(r);
    return ok;
}

void bm_who(const BmCall* c, AdeCaller* out) {
    AdeReq r = {};
    str_copy(r.token, sizeof(r.token), c->token);
    ade_caller(&r, out);
}

bool bm_tab_usable(const AdeCaller* who, const BrowserTabInfo* t) { return !who->s || !strcmp(t->project_id, who->project); }

// [UI] Gives the tab the caller's access (agent/delegate.h delegate_url_allowed).
static void grant(u32 tab, const AdeCaller* who) {
    browser_tab_set_access(tab, who->scope.d.mode, who->scope.d.roots, who->scope.d.root_count);
}

static void open_on_ui(void* u) {
    OpenReq* q = (OpenReq*)u;
    AdeCaller who;
    bm_who(q->call, &who);
    char norm[2048];
    if (*q->url && url_normalize_input(q->url, norm, sizeof(norm)) && !delegate_url_allowed(&who.scope.d, norm, q->why, sizeof(q->why)))
        return;
    // The caller's project: cookies / storage of the agent's tabs stay with it. Project-less chats share one "chats"
    // profile (<data>\browser\p-chats). Unknown callers: the active session's project.
    const char* project = who.s ? who.project
                          : g_sessions.active >= 0 && (u32)g_sessions.active < g_sessions.count ? g_sessions.open[g_sessions.active].project : "";
    q->id = browser_tab_create(q->url, project, true);
    if (!q->id && *project && !who.s) q->id = browser_tab_create(q->url, "", true);
    if (!q->id) return;
    grant(q->id, &who);         // its page loads later (once CDP is attached): already under this access
    browser_tab_select(q->id);  // shows it and focuses the Browser panel
}

u32 bm_tab_open(const char* url, BmCall* c) {
    OpenReq q = {};
    q.call = c;
    q.url = url;
    if (!browser_run_on_ui(open_on_ui, &q, 5000)) {
        bm_errorf(c, "The browser did not respond.");
        return 0;
    }
    if (q.why[0]) {
        bm_errorf(c, "Not allowed: %s.", q.why);
        return 0;
    }
    if (!q.id) {
        bm_errorf(c, browser_state() == BROWSER_READY ? "Could not open a tab (too many tabs open, or the URL is not allowed)."
                                                      : "The browser is not available.");
        return 0;
    }
    bm_set_current(c->token, q.id);
    c->tab = q.id;
    return q.id;
}

static void resolve_on_ui(void* u) {
    ResolveReq* q = (ResolveReq*)u;
    AdeCaller who;
    bm_who(q->call, &who);
    BrowserTabInfo i;
    if (q->want) {
        if (browser_tab_info(q->want, &i)) {
            if (bm_tab_usable(&who, &i)) q->tab = q->want;
            else q->foreign = true;
        }
    } else if (q->current && browser_tab_info(q->current, &i) && bm_tab_usable(&who, &i)) {
        q->tab = q->current;
    } else if (!q->create) {
        const u32 sel = browser_tab_selected();
        if (sel && browser_tab_info(sel, &i) && bm_tab_usable(&who, &i)) {
            q->tab = sel;
            q->user_tab = !i.agent_owned;
        }
    }
    if (q->tab) {
        browser_tab_info(q->tab, &q->info);
        // An agent tab can show what another agent (or a full-mode run) opened: not readable below that.
        if (!q->nav && q->info.agent_owned && !delegate_url_allowed(&who.scope.d, q->info.url, q->why, sizeof(q->why))) return;
        q->why[0] = 0;
        q->user_navigated = browser_take_user_navigated(q->tab);
    }
}

static void nav_check_on_ui(void* u) {
    NavReq* q = (NavReq*)u;
    AdeCaller who;
    bm_who(q->call, &who);
    q->ok = delegate_url_allowed(&who.scope.d, q->url, q->why, sizeof(q->why));
    if (q->ok) grant(q->call->tab, &who);
}

bool bm_nav_allowed(BmCall* c, const char* url) {
    NavReq q = {};
    q.call = c;
    q.url = url;
    if (!browser_run_on_ui(nav_check_on_ui, &q, 5000)) return bm_errorf(c, "The browser did not respond.");
    return q.ok ? true : bm_errorf(c, "Not allowed: %s. Ask the user to open it.", q.why);
}

bool bm_resolve_tab(BmCall* c, const JsonDoc* a, u32 obj, bool create, bool nav) {
    if (browser_state() != BROWSER_READY) return bm_errorf(c, "The browser is not available.");
    ResolveReq* q = (ResolveReq*)calloc(1, sizeof(ResolveReq));
    if (!q) return bm_errorf(c, "out of memory");
    const i64 want = bm_arg_int(a, obj, "tab", 0);
    q->call = c;
    q->want = want > 0 && want < 0x7FFFFFFF ? (u32)want : 0;
    q->current = bm_current(c->token);
    q->create = create;
    q->nav = nav;
    const bool ran = browser_run_on_ui(resolve_on_ui, q, 5000);
    bool ok = true;
    if (!ran) {
        ok = bm_errorf(c, "The browser did not respond.");
    } else if (q->foreign) {
        ok = bm_errorf(c, "Tab %u belongs to another project's browser profile; use your own tabs (browser_tabs).", q->want);
    } else if (q->why[0]) {
        ok = bm_errorf(c, "Tab %u shows a page your session may not read: %s. Navigate it elsewhere first.", q->tab, q->why);
    } else if (q->want && !q->tab) {
        ok = bm_errorf(c, "There is no tab %u. browser_tabs {\"action\":\"list\"} shows the open tabs.", q->want);
    } else if (!q->tab && !create) {
        ok = bm_errorf(c, "No browser tab is open. Open a page with browser_navigate {\"url\": ...}.");
    } else if (q->tab) {
        c->tab = q->tab;
        if (q->tab != q->current) bm_set_current(c->token, q->tab);
        if (q->user_tab)
            bm_notef(c, "[Using tab %u, the user's tab shown in the browser panel: you have no tab of your own.]", q->tab);
        if (q->user_navigated)
            bm_notef(c, "[The user navigated this tab since your last browser action; it now shows %s. Earlier refs are stale.]", q->info.url);
    }
    free(q);
    return ok;
}

void bm_page_header(BmCall* c) {
    BrowserTabInfo i;
    if (!bm_tab_info(c->tab, &i)) return;
    bm_printf(c, "Tab %u%s\nURL: %s\nTitle: %s\n", c->tab, i.loading ? " (still loading)" : "", i.url, i.title);
}

// ---- waiting ----------------------------------------------------------------------------------------------

bool bm_check_dialog(BmCall* c) {
    const u64 after = get_seq(c->tab, 2);
    Vec<char> ev = {};
    u64 last = after;
    cdp_events_read(c->tab, after, "Page.javascriptDialog", &ev, &last);
    char type[32], msg[400];
    u64 seq = 0;
    const bool found = cdp_dialog_opened(ev.data, ev.count, after, type, sizeof(type), msg, sizeof(msg), &seq);
    if (found) {
        set_seq(c->tab, 2, seq);
        // A dialog blocks the page's scripts and input: accept it (prompts get their default text).
        Vec<char> r = {};
        const bool ok = cdp_call_sync(c->tab, "Page.handleJavaScriptDialog", "{\"accept\":true}", &r, 3000);
        vec_free(&r);
        bm_notef(c, "[The page opened a JavaScript %s dialog: \"%s\"%s]", type, msg, ok ? " - accepted automatically." : "");
    }
    vec_free(&ev);
    return found;
}

bool bm_input(BmCall* c, const char* method, const char* params) {
    // Input events are acknowledged after the page handled them; a dialog opened by the handler (alert on click)
    // holds the ack until the dialog closes. Wait briefly, then look for a dialog.
    if (bm_stopping()) return bm_cdp(c, method, params);
    if (cdp_call_sync(c->tab, method, params, &c->res, 1500)) return true;
    char msg[256];
    cdp_error_text(c->res.data, c->res.count, msg, sizeof(msg), nullptr);
    if (strcmp(msg, "timeout") != 0) return false;
    for (int i = 0; i < 20; ++i) {
        if (bm_check_dialog(c)) return true;
        Sleep(50);
    }
    bm_notef(c, "[The page took more than 2.5 s to handle the input (busy script?).]");
    return true;
}

bool bm_wait_load(BmCall* c, u64 after_seq, u32 timeout_ms, bool expect_nav) {
    const f64 t0 = timer_now();
    bool saw_loading = false;
    Vec<char> ev = {};
    bool done = false;
    while (!bm_stopping()) {
        const f64 ms = (timer_now() - t0) * 1000.0;
        ev.count = 0;
        u64 last = 0;
        cdp_events_read(c->tab, after_seq, "Page.", &ev, &last);
        bm_check_dialog(c);
        BrowserTabInfo i;
        if (!bm_tab_info(c->tab, &i)) break;    // tab closed
        if (i.loading) saw_loading = true;
        const bool navigated = strstr(ev.data ? ev.data : "", "\"Page.frameNavigated\"") != nullptr;
        if (cdp_load_fired(ev.data, ev.count, after_seq) && !i.loading) { done = true; break; }
        if (!i.loading && (!expect_nav || saw_loading || navigated || ms > 1000.0)) { done = true; break; }
        if (ms > timeout_ms) break;
        Sleep(40);
    }
    ev.count = 0;
    u64 last = 0;
    cdp_events_read(c->tab, after_seq, "Network.loadingFailed", &ev, &last);
    char err[128];
    if (cdp_document_failed(ev.data, ev.count, after_seq, err, sizeof(err)) && !c->load_error[0]) {
        str_copy(c->load_error, sizeof(c->load_error), err);
        bm_notef(c, "[The page failed to load: %s]", err);
    }
    vec_free(&ev);
    if (!done && !bm_stopping()) bm_notef(c, "[The page is still loading after %u s.]", timeout_ms / 1000);
    return done;
}

void bm_settle(BmCall* c, u64 before_seq) {
    // Give the page a moment to react; when a main-frame navigation began, wait for it.
    Sleep(120);
    Vec<char> ev = {};
    u64 last = 0;
    cdp_events_read(c->tab, before_seq, "Page.frameNavigated", &ev, &last);
    BrowserTabInfo i;
    const bool loading = bm_tab_info(c->tab, &i) && i.loading;
    if (ev.count || loading) {
        bm_wait_load(c, before_seq, 15000, true);
        if (bm_tab_info(c->tab, &i)) bm_notef(c, "[The page navigated to %s - \"%s\". Take a new snapshot.]", i.url, i.title);
    }
    vec_free(&ev);
}

// ---- element helpers --------------------------------------------------------------------------------------

bool bm_ref(BmCall* c, const char* ref, u64* node, char* label, u32 cap) {
    if (!ax_ref_parse(ref, node) || !*node)
        return bm_errorf(c, "\"%s\" is not an element ref: use a ref like e12 from browser_snapshot.", ref);
    char params[96];
    snprintf(params, sizeof(params), "{\"backendNodeId\":%llu}", (unsigned long long)*node);
    if (!bm_cdp(c, "DOM.describeNode", params)) return bm_cdp_fail(c, "Looking up the element");
    if (!cdp_node_label(c->res.data, c->res.count, label, cap)) str_copy(label, cap, ref);
    // Nodes of an earlier document can outlive it (back / forward cache, not yet collected): only nodes in the
    // tab's current document get a node id here.
    if (bm_cdp(c, "DOM.getDocument", "{\"depth\":0}")) {
        snprintf(params, sizeof(params), "{\"backendNodeIds\":[%llu]}", (unsigned long long)*node);
        if (bm_cdp(c, "DOM.pushNodesByBackendIdsToFrontend", params)) {
            JsonDoc d = {};
            u64 id = 1;
            if (json_parse(&d, c->res.data, c->res.count)) {
                const u32 ids = json_get(&d, 0, "nodeIds");
                if (json_kind(&d, ids) == JSON_ARRAY && json_node(&d, ids)->first != JSON_NONE) json_u64(&d, json_node(&d, ids)->first, &id);
            }
            json_free(&d);
            if (!id)
                return bm_errorf(c, "%s (%s) is not on the current page any more (the page navigated or re-rendered since "
                                    "your snapshot). Take a new browser_snapshot and use its refs.", label, ref);
        }
    }
    return true;
}

bool bm_node_center(BmCall* c, u64 node, f64* x, f64* y, bool* no_box) {
    *no_box = false;
    char params[96];
    snprintf(params, sizeof(params), "{\"backendNodeId\":%llu}", (unsigned long long)node);
    if (!bm_cdp(c, "DOM.scrollIntoViewIfNeeded", params)) {
        char msg[256];
        bool stale = false;
        cdp_error_text(c->res.data, c->res.count, msg, sizeof(msg), &stale);
        if (stale) return bm_cdp_fail(c, "Scrolling to the element");
        // e.g. "Node does not have a layout object": no box
    }
    CdpRect r;
    if (!bm_cdp(c, "DOM.getBoxModel", params)) {
        char msg[256];
        bool stale = false;
        cdp_error_text(c->res.data, c->res.count, msg, sizeof(msg), &stale);
        if (stale) return bm_cdp_fail(c, "Locating the element");
        *no_box = true;
        return false;
    }
    if (!cdp_box_rect(c->res.data, c->res.count, false, &r) && !cdp_box_rect(c->res.data, c->res.count, true, &r)) {
        *no_box = true;
        return false;
    }
    *x = r.x + r.w / 2;
    *y = r.y + r.h / 2;
    return true;
}

bool bm_node_object(BmCall* c, u64 node, char* id, u32 cap) {
    char params[96];
    snprintf(params, sizeof(params), "{\"backendNodeId\":%llu}", (unsigned long long)node);
    if (!bm_cdp(c, "DOM.resolveNode", params)) return bm_cdp_fail(c, "Resolving the element");
    JsonDoc d = {};
    bool ok = json_parse(&d, c->res.data, c->res.count);
    if (ok) {
        str_copy(id, cap, json_str(&d, json_get(&d, json_get(&d, 0, "object"), "objectId")));
        ok = id[0] != 0;
    }
    json_free(&d);
    return ok ? true : bm_errorf(c, "Could not resolve the element.");
}

bool bm_call_on(BmCall* c, const char* object_id, const char* fn, const char* args_json) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "objectId");
    jw_str(&w, object_id);
    jw_key(&w, "functionDeclaration");
    jw_str(&w, fn);
    if (args_json) {
        jw_key(&w, "arguments");
        jw_raw(&w, args_json, (u32)strlen(args_json));
    }
    jw_key(&w, "returnByValue");
    jw_bool(&w, true);
    jw_key(&w, "awaitPromise");
    jw_bool(&w, true);
    jw_obj_end(&w);
    buf_append(&p, "", 1);
    bool ok = bm_cdp(c, "Runtime.callFunctionOn", p.data);
    vec_free(&p);
    if (!ok) return bm_cdp_fail(c, "Running a script on the element");
    Vec<char> t = {};
    bool thrown = false;
    cdp_eval_text(c->res.data, c->res.count, 2000, &t, &thrown);
    if (thrown) ok = bm_errorf(c, "Script on the element threw: %s", t.data ? t.data : "");
    vec_free(&t);
    return ok;
}
