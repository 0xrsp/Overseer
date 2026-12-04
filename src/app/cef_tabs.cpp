// Tab table and the tab half of cef_browser.h: browsers (windowless), per-project request contexts, navigation.
#include "app/cef_internal.h"
#include "app/app.h"
#include "app/panel.h"
#include "browser/url_input.h"
#include "config/file_io.h"
#include "core/str.h"
#include "core/timer.h"
#include "project/paths.h"
#include "include/capi/cef_cookie_capi.h"
#include "include/capi/cef_frame_capi.h"
#include <windows.h>
#include <stdio.h>

CefTab g_cef_tabs[BROWSER_MAX_TABS];

namespace {
struct ProfileCtx {
    char project[65];
    cef_request_context_t* ctx;     // owned
};
struct PendingTab {
    char url[2048];
    char project[65];
    u32 opener;
    bool agent;
    bool used;
};
}  // namespace

static ProfileCtx s_ctx[BROWSER_MAX_TABS];
static PendingTab s_pending[8];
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
        if (t.id && t.browser_id == bid) return &t;
    return nullptr;
}

u32 cef_tabs_alive() {
    u32 n = 0;
    for (const CefTab& t : g_cef_tabs)
        if (t.id) ++n;
    return n;
}

// ---- profiles (request contexts) --------------------------------------------------------------------------

static bool profile_dir(const char* project, char* out, u32 cap) {
    char name[80];
    snprintf(name, sizeof(name), "p-%s", project);
    return path_join(out, cap, cef_data_root(), name);
}

// The project's request context, created on first use. "" → null (the global context, <root>\default).
static cef_request_context_t* profile_ctx(const char* project, bool create) {
    if (!project || !*project) return nullptr;
    for (ProfileCtx& p : s_ctx)
        if (p.ctx && !strcmp(p.project, project)) return p.ctx;
    if (!create) return nullptr;
    for (ProfileCtx& p : s_ctx) {
        if (p.ctx) continue;
        char dir[PATH_CAP];
        if (!profile_dir(project, dir, sizeof(dir))) return nullptr;
        cef_request_context_settings_t rs = {};
        rs.size = sizeof(rs);
        rs.cache_path = cef_str_from_utf8(dir);
        rs.persist_session_cookies = 0;
        p.ctx = cef_request_context_create_context(&rs, nullptr);
        cef_str_free(&rs.cache_path);
        if (p.ctx) str_copy(p.project, sizeof(p.project), project);
        return p.ctx;
    }
    return nullptr;
}

void cef_tabs_release_contexts() {
    for (ProfileCtx& p : s_ctx) {
        cef_release(p.ctx);
        p = {};
    }
}

// Recursive delete (bounded depth) of a profile folder.
static void delete_tree(const wchar_t* dir, int depth) {
    if (depth > 32) return;
    wchar_t pat[MAX_PATH * 2];
    _snwprintf_s(pat, ARRAY_COUNT(pat), _TRUNCATE, L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t p[MAX_PATH * 2];
            _snwprintf_s(p, ARRAY_COUNT(p), _TRUNCATE, L"%s\\%s", dir, fd.cFileName);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                delete_tree(p, depth + 1);
            } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveDirectoryW(p);    // junction: remove the link, never follow it
            } else {
                SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

void cef_profiles_wipe_pending(const char* root) {
    wchar_t wroot[MAX_PATH], pat[MAX_PATH * 2];
    wide_from_utf8(wroot, MAX_PATH, root);
    _snwprintf_s(pat, ARRAY_COUNT(pat), _TRUNCATE, L"%s\\*.wipe", wroot);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        wchar_t marker[MAX_PATH * 2], dir[MAX_PATH * 2];
        _snwprintf_s(marker, ARRAY_COUNT(marker), _TRUNCATE, L"%s\\%s", wroot, fd.cFileName);
        wcsncpy_s(dir, ARRAY_COUNT(dir), marker, _TRUNCATE);
        wchar_t* dot = wcsrchr(dir, L'.');
        if (dot) *dot = 0;
        delete_tree(dir, 0);
        DeleteFileW(marker);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void noop_storage_done(void*, u32, bool, const char*, u32) {}

bool browser_clear_profile(const char* project_id) {
    if (browser_state() != BROWSER_READY) return false;
    const char* project = project_id ? project_id : "";
    if (*project && !path_id_ok(project)) return false;
    char dir[PATH_CAP];
    if (*project) profile_dir(project, dir, sizeof(dir));
    else path_join(dir, sizeof(dir), cef_data_root(), "default");
    cef_request_context_t* ctx = *project ? profile_ctx(project, false) : cef_request_context_get_global_context();
    if (!ctx && *project) {
        // Not loaded in this run: nothing holds the folder.
        wchar_t w[MAX_PATH];
        wide_from_utf8(w, MAX_PATH, dir);
        delete_tree(w, 0);
        return true;
    }
    if (ctx) {
        cef_cookie_manager_t* cm = ctx->get_cookie_manager(ctx, nullptr);
        if (cm) {
            cm->delete_cookies(cm, nullptr, nullptr, nullptr);
            cef_release(cm);
        }
        ctx->clear_http_cache(ctx, nullptr);
        if (!*project) cef_release(ctx);    // get_global_context returned a reference
    }
    // Site storage of the origins open in this profile now; everything else at the next start.
    for (CefTab& t : g_cef_tabs) {
        if (!t.id || t.closing || strcmp(t.info.project_id, project) != 0) continue;
        char origin[600], params[700];
        if (!url_origin(t.info.url, origin, sizeof(origin))) continue;
        snprintf(params, sizeof(params), "{\"origin\":\"%s\",\"storageTypes\":\"all\"}", origin);
        cdp_call(t.id, "Storage.clearDataForOrigin", params, noop_storage_done, nullptr);
    }
    char marker[PATH_CAP];
    snprintf(marker, sizeof(marker), "%s.wipe", dir);
    file_write_atomic(marker, "", 0);
    return true;
}

// ---- tabs -------------------------------------------------------------------------------------------------

static void tab_free(CefTab* t) {
    cef_cdp_detach(t);
    cef_tex_release(&t->view);
    cef_tex_release(&t->popup);
    cef_release(t->devtools_reg);
    cef_release(t->host);
    cef_release(t->browser);
    const u32 id = t->id;
    *t = {};
    if (s_selected == id) {
        s_selected = 0;
        u32 best = 0;
        for (const CefTab& o : g_cef_tabs)
            if (o.id && !o.closing && o.order > best) { best = o.order; s_selected = o.id; }
    }
}

void cef_tab_on_closed(CefTab* t) { tab_free(t); }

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
    cef_request_context_t* ctx = profile_ctx(project, true);
    if (*project && !ctx) return 0;
    // Created at about:blank; the real URL loads once CDP events are enabled (cef_cdp_attach).
    cef_string_t u = cef_str_from_utf8("about:blank");
    cef_add_ref(ctx);
    cef_browser_t* b = cef_browser_host_create_browser_sync(&wi, cef_ref_out(cef_client()), &u, &bs, nullptr, ctx);
    cef_str_free(&u);
    if (!b) return 0;

    *t = {};
    t->id = s_next_id++;
    t->order = s_next_order++;
    t->browser = b;
    t->host = b->get_host(b);
    t->browser_id = b->get_identifier(b);
    t->info.id = t->id;
    t->info.agent_owned = agent_owned;
    t->info.loading = true;
    str_copy(t->info.project_id, sizeof(t->info.project_id), project);
    str_copy(t->info.url, sizeof(t->info.url), norm);
    if (strcmp(norm, "about:blank") != 0) str_copy(t->start_url, sizeof(t->start_url), norm);
    else t->info.loading = false;
    cef_cdp_attach(t);
    if (!s_selected || !agent_owned) s_selected = t->id;
    app_wake();
    return t->id;
}

bool browser_tab_close(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    t->closing = true;
    t->host->close_browser(t->host, 1);
    if (s_selected == id) {
        s_selected = 0;
        u32 best = 0;
        for (const CefTab& o : g_cef_tabs)
            if (o.id && !o.closing && o.order > best) { best = o.order; s_selected = o.id; }
    }
    app_wake();
    return true;
}

void cef_tabs_close_all() {
    for (CefTab& t : g_cef_tabs)
        if (t.id && !t.closing) {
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
    cef_frame_t* f = t->browser->get_main_frame(t->browser);
    if (!f) return false;
    cef_string_t u = cef_str_from_utf8(norm);
    f->load_url(f, &u);
    cef_str_free(&u);
    cef_release(f);
    str_copy(t->info.url, sizeof(t->info.url), norm);
    return true;
}

bool browser_back(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    t->browser->go_back(t->browser);
    return true;
}

bool browser_forward(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    t->browser->go_forward(t->browser);
    return true;
}

bool browser_reload(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    t->browser->reload(t->browser);
    return true;
}

bool browser_stop(u32 id) {
    CefTab* t = cef_tab_by_id(id);
    if (!t) return false;
    t->browser->stop_load(t->browser);
    return true;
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
    for (PendingTab& p : s_pending) {
        if (p.used) continue;
        p = {};
        p.used = true;
        p.opener = opener;
        str_copy(p.url, sizeof(p.url), url);
        if (o) {
            str_copy(p.project, sizeof(p.project), o->info.project_id);
            p.agent = o->info.agent_owned;
        }
        app_wake();
        return;
    }
}

void cef_tabs_frame() {
    if (cef_in_pump() || !cef_context_ready()) return;
    for (PendingTab& p : s_pending) {
        if (!p.used) continue;
        p.used = false;
        browser_tab_create(p.url, p.project, p.agent);
    }
    if (!s_start_url_done) {
        // Dev: ADE_BROWSER_URL=<url> opens a tab at start-up (screenshots).
        s_start_url_done = true;
        char url[2048];
        const DWORD n = GetEnvironmentVariableA("ADE_BROWSER_URL", url, sizeof(url));
        if (n && n < sizeof(url) && browser_tab_create(url, "", false)) panel_focus("Browser");
    }
}
