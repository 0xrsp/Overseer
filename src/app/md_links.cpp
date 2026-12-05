// Links in rendered markdown (app/md_render.h): web / mail links open with the shell (Ctrl+click opens http(s)://
// in the integrated Browser panel), local files by path (text/link_target.h; relative paths against the active
// chat's folder), images in the app's image viewer.
#include "agent/fsutil.h"
#include "app/cef_browser.h"
#include "app/image_preview.h"
#include "app/md_render.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/ui_widgets.h"
#include "zc/pathsafe.h"
#include "zc/shellopen.h"
#include "zc/str.h"
#include "text/editor_files.h"
#include "text/link_target.h"
#include <stdio.h>
#include <string.h>

constexpr u64 LINK_IMAGE_MAX = 18 * MiB;        // its base64 stays under the image cache's 24 MiB limit

static u8 resolve(const char* url, u32 len, char* out, u32 cap) {
    char base[PATH_CAP] = "";
    const i32 a = g_sessions.active;
    if (a >= 0 && (u32)a < g_sessions.count)
        state_session_root(g_sessions.open[a].project, g_sessions.open[a].id, false, base, sizeof(base));
    return link_target(url, len, base, out, cap);
}

static const char* file_name(const char* path) {
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

// False when it isn't an image the viewer can show (then it opens like any other file).
static bool show_image(const char* path) {
    Vec<char> bytes = {}, b64 = {};
    char err[160];
    bool ok = fs_read(path, &bytes, LINK_IMAGE_MAX, err, sizeof(err));
    const char* mime = ok ? media_sniff(bytes.data, bytes.count) : nullptr;
    ok = mime && !strncmp(mime, "image/", 6);
    if (ok) {
        base64_encode(bytes.data, bytes.count, &b64);
        ok = b64.count > 0;
    }
    if (ok) image_viewer_open(b64.data, file_name(path));
    vec_free(&bytes);
    vec_free(&b64);
    return ok;
}

bool md_open_link(const char* url, u32 len, bool in_browser) {
    char target[PATH_CAP];
    const u8 kind = resolve(url, len, target, sizeof(target));
    if (kind == LINK_WEB) {
        if (in_browser && url_web_safe(target)) return ui_open_url_in_browser(target);
        return shell_open(target);       // link_target checked it (url_web_safe / mailto rules)
    }
    if (kind != LINK_FILE) return false;
    FsStat st = {};
    if (!fs_stat(target, &st) || !st.exists) {
        char msg[300];
        snprintf(msg, sizeof(msg), "Not found: %s", file_name(target));
        sessui_flash(msg, true);
        return false;
    }
    if (st.is_dir) ui_open_folder(target);
    else if (!link_is_image(target) || !show_image(target)) ui_open_file(target, editor_extract_link_line(url, len));
    return true;
}

void md_link_tooltip(const char* url, u32 len, char* out, u32 cap) {
    char target[PATH_CAP];
    const u8 kind = resolve(url, len, target, sizeof(target));
    if (kind == LINK_WEB) {
        if (url_web_safe(target) && browser_state() == BROWSER_READY)
            snprintf(out, cap, "%s\n(Ctrl+click to open in Browser)", target);
        else snprintf(out, cap, "%s", target);
    } else if (kind == LINK_FILE) {
        const u32 line = editor_extract_link_line(url, len);
        if (link_is_image(target)) snprintf(out, cap, "%s\n(click to preview)", target);
        else if (line > 0) snprintf(out, cap, "%s:%u", target, line);
        else snprintf(out, cap, "%s", target);
    } else snprintf(out, cap, "%.*s\n(this kind of link doesn't open)", (int)(len < 400 ? len : 400), url);
}
