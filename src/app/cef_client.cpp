// The one cef_client_t shared by every tab, with its life span / display / load / request handlers. Tabs are
// found by browser (cef_tab_by_browser). All callbacks run on the UI thread (inside cef_do_message_loop_work).
#include "app/cef_internal.h"
#include "app/app.h"
#include "agent/perm.h"
#include "core/str.h"
#include "core/timer.h"
#include "include/capi/cef_display_handler_capi.h"
#include "include/capi/cef_frame_capi.h"
#include "include/capi/cef_life_span_handler_capi.h"
#include "include/capi/cef_load_handler_capi.h"
#include "include/capi/cef_request_capi.h"
#include "include/capi/cef_request_handler_capi.h"
#include <stdio.h>
#include <string.h>

namespace {
struct Client { cef_client_t cef; CefRefCount rc; };
struct LifeSpan { cef_life_span_handler_t cef; CefRefCount rc; };
struct Display { cef_display_handler_t cef; CefRefCount rc; };
struct Load { cef_load_handler_t cef; CefRefCount rc; };
struct Request { cef_request_handler_t cef; CefRefCount rc; };
}  // namespace

static Client s_client;
static LifeSpan s_life;
static Display s_display;
static Load s_load;
static Request s_request;

static bool is_main_frame(cef_frame_t* f) { return f && f->is_main(f); }

static bool main_frame_blank(cef_browser_t* b) {
    cef_frame_t* f = b->get_main_frame(b);
    if (!f) return true;
    char url[32];
    cef_userfree_to_utf8(f->get_url(f), url, sizeof(url));
    cef_release(f);
    return !url[0] || !strcmp(url, "about:blank");
}

// ---- life span --------------------------------------------------------------------------------------------

static int CEF_CALLBACK on_before_popup(cef_life_span_handler_t*, cef_browser_t* b, cef_frame_t* f, int, const cef_string_t* url,
                                        const cef_string_t*, cef_window_open_disposition_t, int user_gesture,
                                        const cef_popup_features_t*, cef_window_info_t*, cef_client_t**,
                                        cef_browser_settings_t*, cef_dictionary_value_t**, int*) {
    // No native popup windows: a user-initiated window.open / target=_blank opens a tab instead.
    CefTab* t = cef_tab_by_browser(b);
    if (t && user_gesture && url) {
        char u[2048];
        cef_str_to_utf8(url, u, sizeof(u));
        cef_tab_open_popup(t->id, u);
    }
    cef_release(f);
    cef_release(b);
    return 1;
}

static int CEF_CALLBACK do_close(cef_life_span_handler_t*, cef_browser_t* b) {
    cef_release(b);
    return 0;
}

static void CEF_CALLBACK on_before_close(cef_life_span_handler_t*, cef_browser_t* b) {
    CefTab* t = cef_tab_by_browser(b);
    cef_release(b);
    if (t) cef_tab_on_closed(t);
    app_wake();
}

// ---- display ----------------------------------------------------------------------------------------------

static void CEF_CALLBACK on_address_change(cef_display_handler_t*, cef_browser_t* b, cef_frame_t* f, const cef_string_t* url) {
    CefTab* t = cef_tab_by_browser(b);
    if (t && is_main_frame(f) && !t->start_url[0]) cef_str_to_utf8(url, t->info.url, sizeof(t->info.url));
    cef_release(f);
    cef_release(b);
    app_wake();
}

static void CEF_CALLBACK on_title_change(cef_display_handler_t*, cef_browser_t* b, const cef_string_t* title) {
    CefTab* t = cef_tab_by_browser(b);
    if (t) cef_str_to_utf8(title, t->info.title, sizeof(t->info.title));
    cef_release(b);
    app_wake();
}

static int CEF_CALLBACK on_tooltip(cef_display_handler_t*, cef_browser_t* b, cef_string_t* text) {
    CefTab* t = cef_tab_by_browser(b);
    if (t) cef_str_to_utf8(text, t->tooltip, sizeof(t->tooltip));
    cef_release(b);
    app_wake();
    return 1;
}

static void CEF_CALLBACK on_progress(cef_display_handler_t*, cef_browser_t* b, double progress) {
    CefTab* t = cef_tab_by_browser(b);
    if (t) t->info.progress = (f32)progress;
    cef_release(b);
    app_wake();
}

static int CEF_CALLBACK on_cursor_change(cef_display_handler_t*, cef_browser_t* b, cef_cursor_handle_t, cef_cursor_type_t type,
                                         const cef_cursor_info_t*) {
    CefTab* t = cef_tab_by_browser(b);
    if (t) t->cursor = (int)type;
    cef_release(b);
    app_wake();
    return 1;   // the panel sets the ImGui cursor while the view is hovered
}

static int CEF_CALLBACK on_console_message(cef_display_handler_t*, cef_browser_t* b, cef_log_severity_t, const cef_string_t*,
                                           const cef_string_t*, int) {
    cef_release(b);
    return 1;   // not into cef.log: the agent reads console output over CDP
}

// ---- load -------------------------------------------------------------------------------------------------

static void CEF_CALLBACK on_loading_state_change(cef_load_handler_t*, cef_browser_t* b, int loading, int back, int fwd) {
    CefTab* t = cef_tab_by_browser(b);
    if (t) {
        t->info.loading = loading != 0 || t->start_url[0];     // the start URL is still to come
        t->info.can_back = back != 0;
        t->info.can_forward = fwd != 0;
        if (loading) t->crashed = false;
        if (!loading && t->reset_history && !main_frame_blank(b)) {
            t->reset_history = false;
            t->info.can_back = false;   // only the initial about:blank is behind it
            cdp_call(t->id, "Page.resetNavigationHistory", nullptr, nullptr, nullptr);
        }
    }
    cef_release(b);
    app_wake();
}

static void CEF_CALLBACK on_load_start(cef_load_handler_t*, cef_browser_t* b, cef_frame_t* f, cef_transition_type_t) {
    CefTab* t = cef_tab_by_browser(b);
    // A main-frame navigation right after the user typed / clicked in the panel counts as the user's.
    if (t && is_main_frame(f) && t->info.agent_owned && (t->user_nav_pending || timer_now() - t->last_user_input < 2.0)) {
        t->info.user_navigated = true;
        t->user_nav_pending = false;
    }
    if (t && is_main_frame(f)) t->info.load_error[0] = 0;
    cef_release(f);
    cef_release(b);
}

// A failed main-frame navigation shows Chromium's error page without an address change (nor a load start): report
// the URL that failed, so url and title (the error page's, i.e. the host) describe the same navigation.
static void CEF_CALLBACK on_load_error(cef_load_handler_t*, cef_browser_t* b, cef_frame_t* f, cef_errorcode_t code,
                                       const cef_string_t* text, const cef_string_t* failed_url) {
    CefTab* t = cef_tab_by_browser(b);
    if (t && is_main_frame(f) && code != ERR_ABORTED && !t->start_url[0]) {
        cef_str_to_utf8(failed_url, t->info.url, sizeof(t->info.url));
        cef_str_to_utf8(text, t->info.load_error, sizeof(t->info.load_error));
        if (!t->info.load_error[0]) snprintf(t->info.load_error, sizeof(t->info.load_error), "net error %d", (int)code);
    }
    cef_release(f);
    cef_release(b);
    app_wake();
}

// ---- request ----------------------------------------------------------------------------------------------

// Agent tabs load only what their agent may open (browser_tab_set_access): checked for every navigation of every
// frame (links on a file listing, redirects, iframes of local files, history), not only the agent's own. A
// navigation the user just started in the panel is the user's.
static int CEF_CALLBACK on_before_browse(cef_request_handler_t*, cef_browser_t* b, cef_frame_t* f, cef_request_t* req, int, int) {
    CefTab* t = cef_tab_by_browser(b);
    int cancel = 0;
    if (t && req && t->access_mode != PERM_FULL && !t->user_nav_pending && timer_now() - t->last_user_input >= 2.0) {
        char url[8192], why[256] = "local file URL too long to check";
        const u32 n = cef_userfree_to_utf8(req->get_url(req), url, sizeof(url));
        // A URL too long for the buffer is judged by its start only when that can't widen it: web pages.
        if (n + 8 >= sizeof(url) && !_strnicmp(url, "file:", 5)) cancel = 1;
        else if (!cef_tab_url_allowed(t, url, why, sizeof(why))) cancel = 1;
        if (cancel) {
            char line[400];
            snprintf(line, sizeof(line), "blocked navigation in agent tab %u: %s", t->id, why);
            cef_trace(line);
        }
    }
    cef_release(req);
    cef_release(f);
    cef_release(b);
    return cancel;
}

static void CEF_CALLBACK on_render_process_terminated(cef_request_handler_t*, cef_browser_t* b, cef_termination_status_t,
                                                      int, const cef_string_t*) {
    CefTab* t = cef_tab_by_browser(b);
    if (t) {
        t->crashed = true;
        t->info.loading = false;
    }
    cef_release(b);
    app_wake();
}

// ---- client -----------------------------------------------------------------------------------------------

static cef_life_span_handler_t* CEF_CALLBACK get_life_span(cef_client_t*) { return cef_ref_out(&s_life.cef); }
static cef_display_handler_t* CEF_CALLBACK get_display(cef_client_t*) { return cef_ref_out(&s_display.cef); }
static cef_load_handler_t* CEF_CALLBACK get_load(cef_client_t*) { return cef_ref_out(&s_load.cef); }
static cef_request_handler_t* CEF_CALLBACK get_request(cef_client_t*) { return cef_ref_out(&s_request.cef); }
static cef_render_handler_t* CEF_CALLBACK get_render(cef_client_t*) { return cef_ref_out(cef_render_handler()); }

cef_client_t* cef_client() {
    if (s_client.cef.base.size) return &s_client.cef;
    cef_ref_init(&s_life);
    s_life.cef.on_before_popup = on_before_popup;
    s_life.cef.do_close = do_close;
    s_life.cef.on_before_close = on_before_close;
    cef_ref_init(&s_display);
    s_display.cef.on_address_change = on_address_change;
    s_display.cef.on_title_change = on_title_change;
    s_display.cef.on_tooltip = on_tooltip;
    s_display.cef.on_loading_progress_change = on_progress;
    s_display.cef.on_cursor_change = on_cursor_change;
    s_display.cef.on_console_message = on_console_message;
    cef_ref_init(&s_load);
    s_load.cef.on_loading_state_change = on_loading_state_change;
    s_load.cef.on_load_start = on_load_start;
    s_load.cef.on_load_error = on_load_error;
    cef_ref_init(&s_request);
    s_request.cef.on_before_browse = on_before_browse;
    s_request.cef.on_render_process_terminated = on_render_process_terminated;
    cef_ref_init(&s_client);
    s_client.cef.get_life_span_handler = get_life_span;
    s_client.cef.get_display_handler = get_display;
    s_client.cef.get_load_handler = get_load;
    s_client.cef.get_request_handler = get_request;
    s_client.cef.get_render_handler = get_render;
    return &s_client.cef;
}
