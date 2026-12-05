// Browser MCP: tabs, navigation, waiting.
#include "app/browser_mcp_internal.h"
#include "browser/cdp_events.h"
#include "browser/cdp_results.h"
#include "browser/url_input.h"
#include "core/str.h"
#include "core/timer.h"
#include <stdio.h>
#include <stdlib.h>

constexpr u32 LOAD_TIMEOUT = 30000;

// ---- browser_tabs -----------------------------------------------------------------------------------------

namespace {
struct ListReq {
    const BmCall* call;
    BrowserTabInfo tabs[BROWSER_MAX_TABS];
    u32 count, selected;
};
struct TabReq {
    const BmCall* call;
    u32 tab;
    bool ok;
    bool found, usable;
    BrowserTabInfo info;
};
}  // namespace

static void list_tabs(BmCall* c) {
    ListReq* q = (ListReq*)calloc(1, sizeof(ListReq));
    if (!q) {
        bm_errorf(c, "out of memory");
        return;
    }
    q->call = c;
    browser_run_on_ui([](void* u) {
        ListReq* r = (ListReq*)u;
        AdeCaller who;
        bm_who(r->call, &who);
        const u32 n = browser_tab_list(r->tabs, BROWSER_MAX_TABS);
        for (u32 i = 0; i < n; ++i)         // other projects' tabs (their profiles) aren't listed
            if (bm_tab_usable(&who, &r->tabs[i])) {
                if (r->count != i) r->tabs[r->count] = r->tabs[i];
                ++r->count;
            }
        r->selected = browser_tab_selected();
    }, q, 5000);
    const u32 cur = bm_current(c->token);
    if (!q->count) bm_printf(c, "No tabs are open.\n");
    for (u32 i = 0; i < q->count; ++i) {
        const BrowserTabInfo& t = q->tabs[i];
        bm_printf(c, "%s tab %u (%s%s%s): %s - \"%s\"\n", t.id == cur ? "*" : " ", t.id, t.agent_owned ? "agent" : "user",
                  t.id == q->selected ? ", shown" : "", t.loading ? ", loading" : "", t.url, t.title);
    }
    free(q);
}

void bm_tool_tabs(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* action = bm_arg_str(a, obj, "action");
    const i64 tab = bm_arg_int(a, obj, "tab", 0);
    if (browser_state() != BROWSER_READY) {
        bm_errorf(&c, "The browser is not available.");
    } else if (!strcmp(action, "list")) {
        list_tabs(&c);
    } else if (!strcmp(action, "new")) {
        const char* url = bm_arg_str(a, obj, "url");
        const u64 seq = cdp_events_last_seq();
        if (bm_tab_open(url, &c)) {
            if (*url) bm_wait_load(&c, seq, LOAD_TIMEOUT, true);
            bm_printf(&c, "Opened tab %u (now your current tab).\n", c.tab);
            if (*url) bm_page_header(&c);
        }
    } else if (!strcmp(action, "select") || !strcmp(action, "close")) {
        const bool close = action[0] == 'c';
        const u32 id = tab > 0 && tab < 0x7FFFFFFF ? (u32)tab : close ? bm_current(c.token) : 0;
        TabReq q = {};
        q.call = &c;
        q.tab = id;
        if (id)
            browser_run_on_ui([](void* u) {
                TabReq* r = (TabReq*)u;
                AdeCaller who;
                bm_who(r->call, &who);
                r->found = browser_tab_info(r->tab, &r->info);
                r->usable = r->found && bm_tab_usable(&who, &r->info);
            }, &q, 5000);
        if (!id) {
            bm_errorf(&c, "Give the tab id (from browser_tabs {\"action\":\"list\"}).");
        } else if (!q.found) {
            bm_errorf(&c, "There is no tab %u.", id);
        } else if (!q.usable) {
            bm_errorf(&c, "Tab %u belongs to another project's browser profile; use your own tabs.", id);
        } else if (close && !q.info.agent_owned) {
            bm_errorf(&c, "Tab %u is the user's tab; only tabs you opened can be closed.", id);
        } else {
            browser_run_on_ui([](void* u) { TabReq* r = (TabReq*)u; r->ok = browser_tab_select(r->tab); }, &q, 5000);
            if (close) {
                browser_run_on_ui([](void* u) { TabReq* r = (TabReq*)u; r->ok = browser_tab_close(r->tab); }, &q, 5000);
                if (bm_current(c.token) == id) bm_set_current(c.token, 0);
                bm_printf(&c, "Closed tab %u.\n", id);
            } else {
                bm_set_current(c.token, id);
                c.tab = id;
                bm_printf(&c, "Tab %u is now your current tab and is shown in the panel.\n", id);
                bm_page_header(&c);
            }
        }
    } else {
        bm_errorf(&c, "action must be list, new, close or select.");
    }
    bm_end(&c);
}

// ---- navigation -------------------------------------------------------------------------------------------

void bm_tool_navigate(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* url = bm_arg_str(a, obj, "url");
    char norm[2048];
    if (!url_normalize_input(url, norm, sizeof(norm))) {
        bm_errorf(&c, "\"%s\" is not a URL the browser can open (javascript: URLs are refused).", url);
    } else if (bm_resolve_tab(&c, a, obj, true, true)) {
        const u64 seq = cdp_events_last_seq();
        bool started = false;
        if (!c.tab) {
            started = bm_tab_open(norm, &c) != 0;
        } else if (bm_nav_allowed(&c, norm)) {
            Vec<char> p = {};
            JsonWriter w;
            jw_init(&w, &p);
            jw_obj_begin(&w);
            jw_key(&w, "url");
            jw_str(&w, norm);
            jw_key(&w, "transitionType");
            jw_str(&w, "typed");
            jw_obj_end(&w);
            buf_append(&p, "", 1);
            started = bm_cdp(&c, "Page.navigate", p.data);
            vec_free(&p);
            if (started) {
                JsonDoc d = {};
                if (json_parse(&d, c.res.data, c.res.count)) {
                    const char* err = json_str(&d, json_get(&d, 0, "errorText"));
                    str_copy(c.load_error, sizeof(c.load_error), err);
                }
                json_free(&d);
            } else {
                // The tab's browser may not exist yet (new profile): navigate through the tab API.
                struct Nav { u32 tab; const char* url; bool ok; } n = { c.tab, norm, false };
                browser_run_on_ui([](void* u) { Nav* q = (Nav*)u; q->ok = browser_navigate(q->tab, q->url); }, &n, 5000);
                started = n.ok;
                if (!started) bm_cdp_fail(&c, "Navigation");
            }
        }
        if (started) {
            bm_wait_load(&c, seq, LOAD_TIMEOUT, true);
            if (c.load_error[0])
                bm_errorf(&c, "Could not load %s: %s%s", norm, c.load_error,
                          strstr(c.load_error, "CONNECTION_REFUSED") ? " (is the server running on that port?)" : "");
            else bm_page_header(&c);
        }
    }
    bm_end(&c);
}

namespace {
enum HistOp { HIST_BACK, HIST_FORWARD, HIST_RELOAD };
struct HistReq {
    u32 tab;
    u8 op;
    bool ok;
};
}  // namespace

static void history(const JsonDoc* a, u32 obj, McpToolResult* out, u8 op) {
    BmCall c;
    bm_begin(&c, out);
    if (bm_resolve_tab(&c, a, obj, false, true)) {
        BrowserTabInfo i;
        if (!bm_tab_info(c.tab, &i)) {
            bm_errorf(&c, "The tab is gone.");
        } else if ((op == HIST_BACK && !i.can_back) || (op == HIST_FORWARD && !i.can_forward)) {
            bm_errorf(&c, "There is no %s page in this tab's history.", op == HIST_BACK ? "previous" : "next");
        } else {
            const u64 seq = cdp_events_last_seq();
            HistReq q = { c.tab, op, false };
            browser_run_on_ui([](void* u) {
                HistReq* r = (HistReq*)u;
                r->ok = r->op == HIST_BACK ? browser_back(r->tab) : r->op == HIST_FORWARD ? browser_forward(r->tab) : browser_reload(r->tab);
            }, &q, 5000);
            if (!q.ok) {
                bm_errorf(&c, "The tab could not do that right now.");
            } else {
                bm_wait_load(&c, seq, LOAD_TIMEOUT, true);
                bm_page_header(&c);
            }
        }
    }
    bm_end(&c);
}

void bm_tool_back(void*, const JsonDoc* a, u32 obj, McpToolResult* out) { history(a, obj, out, HIST_BACK); }
void bm_tool_forward(void*, const JsonDoc* a, u32 obj, McpToolResult* out) { history(a, obj, out, HIST_FORWARD); }
void bm_tool_reload(void*, const JsonDoc* a, u32 obj, McpToolResult* out) { history(a, obj, out, HIST_RELOAD); }

// ---- browser_wait -----------------------------------------------------------------------------------------

// JS returning "" when every DOM condition holds, else what is missing.
static void wait_expr(Vec<char>* js, const char* text, const char* gone, const char* sel) {
    buf_printf(js, "(()=>{const b=document.body?document.body.innerText:'';const m=[];");
    if (*text) {
        buf_printf(js, "if(!b.includes(");
        js_string(js, text);
        buf_printf(js, "))m.push('text');");
    }
    if (*gone) {
        buf_printf(js, "if(b.includes(");
        js_string(js, gone);
        buf_printf(js, "))m.push('gone_text');");
    }
    if (*sel) {
        buf_printf(js, "{const e=document.querySelector(");
        js_string(js, sel);
        buf_printf(js, ");if(!e||!(e.offsetWidth||e.offsetHeight||e.getClientRects().length))m.push('selector');}");
    }
    buf_printf(js, "return m.join(', ')})()");
}

void bm_tool_wait(void*, const JsonDoc* a, u32 obj, McpToolResult* out) {
    BmCall c;
    bm_begin(&c, out);
    const char* text = bm_arg_str(a, obj, "text");
    const char* gone = bm_arg_str(a, obj, "gone_text");
    const char* sel = bm_arg_str(a, obj, "selector");
    const bool idle = bm_arg_bool(a, obj, "network_idle", false);
    const bool dom = *text || *gone || *sel;
    i64 ms = bm_arg_int(a, obj, "ms", dom || idle ? 10000 : 1000);
    if (ms < 0) ms = 0;
    if (ms > 30000) ms = 30000;
    if (!dom && !idle) {
        bm_sleep((u32)ms);
        bm_printf(&c, "Waited %.1f s.", (f64)ms / 1000.0);
        bm_end(&c);
        return;
    }
    if (bm_resolve_tab(&c, a, obj, false)) {
        Vec<char> js = {}, params = {}, ev = {}, val = {};
        if (dom) {
            wait_expr(&js, text, gone, sel);
            JsonWriter w;
            jw_init(&w, &params);
            jw_obj_begin(&w);
            jw_key(&w, "expression");
            jw_str_n(&w, js.data, js.count);
            jw_key(&w, "returnByValue");
            jw_bool(&w, true);
            jw_obj_end(&w);
            buf_append(&params, "", 1);
        }
        const f64 t0 = timer_now();
        f64 idle_since = 0;
        char missing[128] = "";
        bool met = false;
        while (!bm_stopping()) {
            const f64 now = timer_now();
            bool ok = true;
            missing[0] = 0;
            if (dom) {
                if (!bm_cdp(&c, "Runtime.evaluate", params.data, 5000)) {
                    bm_cdp_fail(&c, "Checking the page");
                    break;
                }
                bool thrown = false;
                val.count = 0;
                cdp_eval_text(c.res.data, c.res.count, 200, &val, &thrown);
                if (thrown) {
                    bm_errorf(&c, "The condition could not be checked: %s", val.data ? val.data : "");
                    break;
                }
                if (val.count && val.data[0]) {
                    ok = false;
                    str_copy(missing, sizeof(missing), val.data);
                }
            }
            if (idle) {
                ev.count = 0;
                u64 last = 0;
                cdp_events_read(c.tab, 0, nullptr, &ev, &last);
                const u64 nav = cdp_last_main_navigation(ev.data, ev.count);
                if (net_pending(ev.data, ev.count, nav)) idle_since = 0;
                else if (idle_since == 0) idle_since = now;
                if (idle_since == 0 || now - idle_since < 0.5) {
                    ok = false;
                    str_append(missing, sizeof(missing), *missing ? ", network_idle" : "network_idle");
                }
            }
            if (ok) {
                met = true;
                break;
            }
            if ((now - t0) * 1000.0 >= (f64)ms) break;
            bm_check_dialog(&c);
            bm_sleep(100);
        }
        if (met) bm_printf(&c, "Condition met after %.1f s.", timer_now() - t0);
        else if (!c.error) bm_errorf(&c, "Timed out after %.1f s; not met: %s.", (f64)ms / 1000.0, missing);
        vec_free(&js);
        vec_free(&params);
        vec_free(&ev);
        vec_free(&val);
    }
    bm_end(&c);
}
