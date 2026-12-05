// Browser profiles: one request context per project (cookies / storage / cache under <data>\browser\p-<id>), the
// global context for "" (<data>\browser\default), "clear profile", and wiping folders queued for deletion.
#include "app/cef_internal.h"
#include "app/app.h"
#include "browser/url_input.h"
#include "config/file_io.h"
#include "core/json.h"
#include "zc/str.h"
#include "project/paths.h"
#include "include/capi/cef_callback_capi.h"
#include "include/capi/cef_cookie_capi.h"
#include "include/capi/cef_request_context_handler_capi.h"
#include <windows.h>
#include <stdio.h>

namespace {
struct ProfileCtx {
    char project[65];
    cef_request_context_t* ctx;     // owned
    bool ready;                     // on_request_context_initialized ran (browsers can be created)
};
struct CtxHandler { cef_request_context_handler_t cef; CefRefCount rc; };
}  // namespace

static ProfileCtx s_ctx[BROWSER_MAX_TABS];
static CtxHandler s_handler;

static bool profile_dir(const char* project, char* out, u32 cap) {
    char name[80];
    snprintf(name, sizeof(name), "p-%s", project);
    return path_join(out, cap, cef_data_root(), name);
}

static void CEF_CALLBACK on_ctx_initialized(cef_request_context_handler_t*, cef_request_context_t* rc) {
    for (ProfileCtx& p : s_ctx)
        if (p.ctx && rc && p.ctx->is_same(p.ctx, cef_ref_out(rc))) p.ready = true;
    cef_release(rc);
    cef_kick();     // pending tabs get their browsers (cef_tabs_frame)
}

cef_request_context_t* cef_profile_ctx(const char* project, bool create, bool* ready) {
    *ready = true;
    if (!project || !*project) return nullptr;
    for (ProfileCtx& p : s_ctx)
        if (p.ctx && !strcmp(p.project, project)) {
            *ready = p.ready;
            return p.ctx;
        }
    if (!create) return nullptr;
    if (!s_handler.cef.base.size) {
        cef_ref_init(&s_handler);
        s_handler.cef.on_request_context_initialized = on_ctx_initialized;
    }
    for (ProfileCtx& p : s_ctx) {
        if (p.ctx) continue;
        char dir[PATH_CAP];
        if (!profile_dir(project, dir, sizeof(dir))) return nullptr;
        cef_request_context_settings_t rs = {};
        rs.size = sizeof(rs);
        rs.cache_path = cef_str_from_utf8(dir);
        rs.persist_session_cookies = 0;
        str_copy(p.project, sizeof(p.project), project);
        p.ready = false;
        p.ctx = cef_request_context_create_context(&rs, cef_ref_out(&s_handler.cef));
        cef_str_free(&rs.cache_path);
        *ready = p.ready;   // may already be set if initialization completed synchronously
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

// Recursive delete (bounded depth) of a profile folder; junctions are unlinked, never followed.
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
                RemoveDirectoryW(p);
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
    wide_from_utf8_trunc(wroot, MAX_PATH, root);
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

static void noop_done(void*, u32, bool, const char*, u32) {}

namespace {
struct Done { cef_completion_callback_t cef; CefRefCount rc; };
struct CookiesDone { cef_delete_cookies_callback_t cef; CefRefCount rc; };
}  // namespace
static Done s_done;
static CookiesDone s_cookies_done;
static void CEF_CALLBACK on_cleared(cef_completion_callback_t*) { cef_trace("profile: cache cleared"); }
static void CEF_CALLBACK on_cookies_deleted(cef_delete_cookies_callback_t*, int) { cef_trace("profile: cookies deleted"); }

bool browser_clear_profile(const char* project_id) {
    if (browser_state() != BROWSER_READY || !cef_on_ui_thread()) return false;
    const char* project = project_id ? project_id : "";
    if (*project && !path_id_ok(project)) return false;
    char dir[PATH_CAP];
    if (*project) profile_dir(project, dir, sizeof(dir));
    else path_join(dir, sizeof(dir), cef_data_root(), "default");
    bool ready = false;
    cef_request_context_t* ctx = *project ? cef_profile_ctx(project, false, &ready) : cef_request_context_get_global_context();
    if (!ctx && *project) {
        // Not loaded in this run: nothing holds the folder.
        wchar_t w[MAX_PATH];
        wide_from_utf8_trunc(w, MAX_PATH, dir);
        delete_tree(w, 0);
        return true;
    }
    if (ctx && (ready || !*project)) {
        // Real (no-op) completion callbacks: a null one crashed CEF 158 later for non-global contexts.
        if (!s_done.cef.base.size) {
            cef_ref_init(&s_done);
            s_done.cef.on_complete = on_cleared;
            cef_ref_init(&s_cookies_done);
            s_cookies_done.cef.on_complete = on_cookies_deleted;
        }
        cef_cookie_manager_t* cm = ctx->get_cookie_manager(ctx, nullptr);
        if (cm) {
            cm->delete_cookies(cm, nullptr, nullptr, cef_ref_out(&s_cookies_done.cef));
            cef_release(cm);
        }
        ctx->clear_http_cache(ctx, cef_ref_out(&s_done.cef));
    }
    if (!*project) cef_release(ctx);    // get_global_context returned a reference
    // Site storage of the origins open in this profile now; everything else at the next start.
    for (CefTab& t : g_cef_tabs) {
        if (!t.id || t.closing || !t.host || strcmp(t.info.project_id, project) != 0) continue;
        char origin[600];
        if (!url_origin(t.info.url, origin, sizeof(origin))) continue;
        Vec<char> params = {};      // the URL may be one a page or agent typed (failed navigation): escaped
        JsonWriter w;
        jw_init(&w, &params);
        jw_obj_begin(&w);
        jw_key(&w, "origin");
        jw_str(&w, origin);
        jw_key(&w, "storageTypes");
        jw_str(&w, "all");
        jw_obj_end(&w);
        buf_append(&params, "", 1);
        cdp_call(t.id, "Storage.clearDataForOrigin", params.data, noop_done, nullptr);
        vec_free(&params);
    }
    char marker[PATH_CAP];
    snprintf(marker, sizeof(marker), "%s.wipe", dir);
    file_write_atomic(marker, "", 0);
    return true;
}
