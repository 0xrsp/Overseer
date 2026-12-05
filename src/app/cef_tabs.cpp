// Tab table and the tab half of cef_browser.h: windowless browsers, navigation, deferred creation. A tab exists
// as soon as it is created; its browser follows once the project's request context is initialized
// (cef_profiles.cpp) — until then `browser` / `host` are null.
#include "app/cef_internal.h"
#include "app/app.h"
#include "app/panel.h"
#include "agent/delegate.h"
#include "agent/perm.h"
#include "browser/url_input.h"
#include "core/str.h"
#include "project/paths.h"
#include "include/capi/cef_frame_capi.h"
#include <windows.h>

CefTab g_cef_tabs[BROWSER_MAX_TABS];

namespace {
struct PopupReq {
    char url[2048];
    char project[65];
    u32 opener;                 // its access carries over to the popup
    bool agent;
    bool used;
};
}  // namespace

static PopupReq s_popups[8];
static u32 s_next_id = 1, s_next_order = 1;
static u32 s_selected;
static bool s_start_url_done;

CefTab* cef_tab_by_id(u32 id) {
    if (!id) return nullptr;
    for (CefTab& t : g_cef_tabs)
        if (t.id == id && !t.closing) return &t;
    return nullptr;
}

CefTab* cef_tab_by_browser(cef_browser_t* b) {
    if (!b) return nullptr;
    const int bid = b->get_identifier(b);
    for (CefTab& t : g_cef_tabs)
        if (t.id && t.browser && t.browser_id == bid) return &t;
    return nullptr;
}

u32 cef_tabs_alive() {
    u32 n = 0;
    for (const CefTab& t : g_cef_tabs)
        if (t.id) ++n;
    return n;
}

static void select_newest() {
    s_selected = 0;
    u32 best = 0;
    for (const CefTab& o : g_cef_tabs)
        if (o.id && !o.closing && o.order > best) { best = o.order; s_selected = o.id; }
}

static void tab_free(CefTab* t) {
    cef_cdp_detach(t);
    cef_tex_release(&t->view);
    cef_tex_release(&t->popup);
    cef_release(t->devtools_reg);
    cef_release(t->host);
    cef_release(t->browser);
    const u32 id = t->id;
    *t = {};
    if (s_selected == id) select_newest();
}

void cef_tab_on_closed(CefTab* t) { tab_free(t); }

// The browser for a tab whose context is ready. Created at about:blank: the real URL loads once CDP events are on
// (cef_cdp_attach), then the blank entry is dropped from the history (cef_client.cpp). An empty URL would start
// no renderer (CDP wouldn't attach).
static bool create_browser(CefTab* t, cef_request_context_t* ctx) {
    cef_window_info_t wi = {};
    wi.size = sizeof(wi);
    wi.windowless_rendering_enabled = 1;
    char env[8];
    wi.shared_texture_enabled = !cef_shared_texture_failed() && !GetEnvironmentVariableA("ADE_BROWSER_SOFTWARE", env, sizeof(env));
    wi.parent_window = (HWND)app_hwnd();
    wi.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
    cef_browser_settings_t bs = {};
    bs.size = sizeof(bs);
    bs.windowless_frame_rate = 60;
    bs.background_color = 0xFFFFFFFFu;
    cef_string_t u = cef_str_from_utf8("about:blank");
    cef_add_ref(ctx);
    cef_browser_t* b = cef_browser_host_create_browser_sync(&wi, cef_ref_out(cef_client()), &u, &bs, nullptr, ctx);
    cef_str_free(&u);
    if (!b) return false;
    t->browser = b;
    t->host = b->get_host(b);
    t->browser_id = b->get_identifier(b);
    cef_cdp_attach(t);
    app_wake();
    return true;
}

u32 browser_tab_create(const char* url, const char* project_id, bool agent_owned) {
    if (browser_state() != BROWSER_READY || !cef_on_ui_thread()) return 0;
    const char* project = project_id ? project_id : "";
    if (*project && (!path_id_ok(project) || strlen(project) > 64)) return 0;
    char norm[2048];
    if (!url_normalize_input(url, norm, sizeof(norm))) return 0;
    CefTab* t = nullptr;
    for (CefTab& s : g_cef_tabs)
        if (!s.id) { t = &s; break; }
    if (!t) return 0;
    bool ready = false;
    cef_request_context_t* ctx = cef_profile_ctx(project, true, &ready);
    if (*project && !ctx) return 0;

    *t = {};
    t->id = s_next_id++;
    t->order = s_next_order++;
    t->info.id = t->id;
    t->info.agent_owned = agent_owned;
    t->info.loading = true;
    t->access_mode = agent_owned ? (u8)PERM_ASK : (u8)PERM_FULL;     // agent tabs: web pages until the MCP grants more
    str_copy(t->info.project_id, sizeof(t->info.project_id), project);
    str_copy(t->info.url, sizeof(t->info.url), norm);
    if (strcmp(norm, "about:blank") != 0) str_copy(t->start_url, sizeof(t->start_url), norm);
    if (ready && !create_browser(t, ctx)) {
        *t = {};
        return 0;
    }
    if (!s_selected || !agent_owned) s_selected = t->id;
    app_wake();
    return t->id;
}

bool browser_tab_close(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    if (!t->host) {
        tab_free(t);        // its browser was never created
    } else {
        t->closing = true;
        t->host->close_browser(t->host, 1);
        if (s_selected == id) select_newest();
    }
    app_wake();
    return true;
}

void cef_tabs_close_all() {
    for (CefTab& t : g_cef_tabs) {
        if (!t.id || t.closing) continue;
        if (!t.host) {
            tab_free(&t);
            continue;
        }
        t.closing = true;
        t.host->close_browser(t.host, 1);
    }
}

u32 browser_tab_list(BrowserTabInfo* out, u32 cap) {
    // Strip order = creation order.
    u32 n = 0, last = 0;
    while (n < cap) {
        const CefTab* next = nullptr;
        for (const CefTab& t : g_cef_tabs)
            if (t.id && !t.closing && t.order > last && (!next || t.order < next->order)) next = &t;
        if (!next) break;
        out[n++] = next->info;
        last = next->order;
    }
    return n;
}

bool browser_tab_info(u32 id, BrowserTabInfo* out) {
    const CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    *out = t->info;
    return true;
}

bool browser_tab_select(u32 id) {
    if (!cef_tab_by_id(id)) return false;
    s_selected = id;
    panel_focus("Browser");
    app_wake();
    return true;
}

u32 browser_tab_selected() { return cef_tab_by_id(s_selected) ? s_selected : 0; }

void cef_tab_mark_user_nav(CefTab* t) {
    if (t && t->info.agent_owned) t->user_nav_pending = true;
}

bool browser_navigate(u32 id, const char* url) {
    CefTab* t = cef_tab_by_id(id);
    char norm[2048];
    if (!t || !url_normalize_input(url, norm, sizeof(norm))) return false;
    str_copy(t->info.url, sizeof(t->info.url), norm);
    if (!t->browser || t->start_url[0]) {
        str_copy(t->start_url, sizeof(t->start_url), norm);    // loads when the browser is up
        return true;
    }
    cef_frame_t* f = t->browser->get_main_frame(t->browser);
    if (!f) return false;
    cef_string_t u = cef_str_from_utf8(norm);
    f->load_url(f, &u);
    cef_str_free(&u);
    cef_release(f);
    return true;
}

static cef_browser_t* live_browser(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    return t ? t->browser : nullptr;
}

bool browser_back(u32 id) {
    cef_browser_t* b = live_browser(id);
    if (b) b->go_back(b);
    return b != nullptr;
}

bool browser_forward(u32 id) {
    cef_browser_t* b = live_browser(id);
    if (b) b->go_forward(b);
    return b != nullptr;
}

bool browser_reload(u32 id) {
    cef_browser_t* b = live_browser(id);
    if (b) b->reload(b);
    return b != nullptr;
}

bool browser_stop(u32 id) {
    cef_browser_t* b = live_browser(id);
    if (b) b->stop_load(b);
    return b != nullptr;
}

bool browser_tab_set_access(u32 id, u8 mode, const char* const* roots, u32 root_count) {
    CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    t->access_mode = mode < PERM_MODE_COUNT ? mode : (u8)PERM_PLAN;
    t->access_root_count = 0;
    for (u32 i = 0; i < root_count && t->access_root_count < BROWSER_ACCESS_ROOTS; ++i)
        if (roots[i] && *roots[i]) str_copy(t->access_roots[t->access_root_count++], sizeof(t->access_roots[0]), roots[i]);
    return true;
}

bool cef_tab_url_allowed(const CefTab* t, const char* url, char* why, u32 cap) {
    const char* roots[BROWSER_ACCESS_ROOTS];
    for (u32 i = 0; i < t->access_root_count; ++i) roots[i] = t->access_roots[i];
    DelegateScope s = {};
    s.mode = t->access_mode;
    s.roots = roots;
    s.root_count = t->access_root_count;
    return delegate_url_allowed(&s, url, why, cap);
}

bool browser_take_user_navigated(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    if (!t || !t->info.user_navigated) return false;
    t->info.user_navigated = false;
    return true;
}

// ---- deferred work ----------------------------------------------------------------------------------------

void cef_tab_open_popup(u32 opener, const char* url) {
    const CefTab* o = cef_tab_by_id(opener);
    for (PopupReq& p : s_popups) {
        if (p.used) continue;
        p = {};
        p.used = true;
        str_copy(p.url, sizeof(p.url), url);
        p.opener = opener;
        if (o) {
            str_copy(p.project, sizeof(p.project), o->info.project_id);
            p.agent = o->info.agent_owned;
        }
        cef_kick();
        return;
    }
}

void cef_tabs_frame() {
    if (cef_in_pump() || !cef_context_ready()) return;
    for (CefTab& t : g_cef_tabs) {
        if (!t.id || t.closing || t.browser || t.crashed) continue;
        bool ready = false;
        cef_request_context_t* ctx = cef_profile_ctx(t.info.project_id, true, &ready);
        if (ready && !create_browser(&t, ctx)) {
            t.crashed = true;       // shown as failed; closing the tab frees it
            t.info.loading = false;
        }
    }
    for (PopupReq& p : s_popups) {
        if (!p.used) continue;
        p.used = false;
        // The popup gets the opener's access (set before its URL loads, see create_browser).
        const u32 id = browser_tab_create(p.url, p.project, p.agent);
        const CefTab* o = cef_tab_by_id(p.opener);
        if (id && o) {
            const char* roots[BROWSER_ACCESS_ROOTS];
            for (u32 i = 0; i < o->access_root_count; ++i) roots[i] = o->access_roots[i];
            browser_tab_set_access(id, o->access_mode, roots, o->access_root_count);
        }
    }
    if (!s_start_url_done) {
        // Dev: ADE_BROWSER_URL=<url> opens a tab at start-up (screenshots).
        s_start_url_done = true;
        char url[2048];
        const DWORD n = GetEnvironmentVariableA("ADE_BROWSER_URL", url, sizeof(url));
        if (n && n < sizeof(url) && browser_tab_create(url, "", false)) panel_focus("Browser");
    }
}
