// ade UI tools: a chat's changed files (chat_changes list / diff, chat_changes_revert, chat_changes_show), open_file,
// notify, panel_show. Same rules as the chat tools (ade_mcp_internal.h): app state only on the UI thread (ade_run),
// a chat's changes only for callers that may read it (ade_chat_readable).
#include "app/ade_mcp_internal.h"
#include "agent/fsutil.h"
#include "agent/glob.h"
#include "agent/perm.h"
#include "app/app.h"
#include "app/changes_panel.h"
#include "app/editor_window.h"
#include "app/image_preview.h"
#include "app/notify.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/toast.h"
#include "project/chats.h"
#include "text/ade_show.h"
#include "text/editor_files.h"
#include "zc/base64.h"
#include "zc/pathsafe.h"
#include "zc/shellopen.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

constexpr u32 UI_DIFF_DEFAULT = 20000;          // chat_changes diff budget (characters)
constexpr u32 UI_LIST_MAX = 300;                // files listed
constexpr u32 UI_NOTIFY_MAX = 200;              // notify text bytes (the toast holds 255 with the chat title)
constexpr u32 UI_NOTIFY_TITLE_MAX = 48;
constexpr f64 UI_NOTIFY_GAP = 5.0;              // seconds between two notifications of one caller
constexpr u64 UI_IMAGE_MAX = 18 * MiB;          // its base64 stays under the image cache's 24 MiB limit

static void tool_changes(void*, const JsonDoc* a, u32 o, McpToolResult* out);
static void tool_changes_revert(void*, const JsonDoc* a, u32 o, McpToolResult* out);
static void tool_changes_show(void*, const JsonDoc* a, u32 o, McpToolResult* out);
static void tool_open_file(void*, const JsonDoc* a, u32 o, McpToolResult* out);
static void tool_notify(void*, const JsonDoc* a, u32 o, McpToolResult* out);
static void tool_panel_show(void*, const JsonDoc* a, u32 o, McpToolResult* out);

#define UI_CHAT_PROP "\"chat\":{\"type\":\"string\",\"description\":\"Chat reference \\\"<project>/<session id>\\\" from chat_list (default: your own chat)\"}"
#define UI_PATH_PROP "\"path\":{\"type\":\"string\",\"description\":\"A changed file: absolute, or relative as chat_changes lists it\"}"

static const McpToolDef TOOLS[] = {
    { "chat_changes",
      "The files a chat changed, as the user's Changes panel shows them: list (path, +/- lines, created / deleted / "
      "binary) or diff (unified diff against the content before the chat touched it; one file, or all within "
      "max_chars). The chat must be open. Another chat's files outside your folders are listed without content "
      "unless you are in full mode.",
      "{\"type\":\"object\",\"properties\":{" UI_CHAT_PROP ","
      "\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"diff\"],\"description\":\"Default list\"}," UI_PATH_PROP ","
      "\"max_chars\":{\"type\":\"integer\",\"minimum\":1000,\"maximum\":200000,\"description\":\"diff text budget (default 20000)\"}},"
      "\"additionalProperties\":false}",
      tool_changes, MCP_TOOL_READONLY },
    { "chat_changes_revert",
      "Revert one file a chat changed to its content before that chat touched it (a file the chat created is "
      "deleted), like the Changes panel's Revert file. Edits made to it since are lost too. Only files inside your "
      "folders unless you are in full mode; never in plan mode.",
      "{\"type\":\"object\",\"properties\":{" UI_CHAT_PROP "," UI_PATH_PROP "},\"required\":[\"path\"],\"additionalProperties\":false}",
      tool_changes_revert, MCP_TOOL_EDITS },
    { "chat_changes_show",
      "Show the user a chat's changes: switches to that chat (opens its tab when needed) and brings the Changes panel "
      "forward, with a file selected when given.",
      "{\"type\":\"object\",\"properties\":{" UI_CHAT_PROP "," UI_PATH_PROP "},\"additionalProperties\":false}",
      tool_changes_show, 0 },
    { "open_file",
      "Show the user a file: images in the app's viewer, text / markdown / source files in Overseer's built-in editor "
      "(jumping to line when given), and other documents in their default program. Never opens programs, scripts, "
      "shortcuts, web pages or files without a known type. Only inside your session's folders unless you are in full "
      "mode.",
      "{\"type\":\"object\",\"properties\":{"
      "\"path\":{\"type\":\"string\",\"minLength\":1,\"description\":\"Absolute, or relative to your working folder\"},"
      "\"line\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"Line of interest (jumped to directly in Overseer's editor; external programs don't take it)\"}},"
      "\"required\":[\"path\"],\"additionalProperties\":false}",
      tool_open_file, 0 },
    { "notify",
      "Show the user a short one-line notification in the app (marked with your chat's title), e.g. when a long task "
      "is done or needs them. attention also flashes the taskbar button when the app isn't in front. At most one per "
      "5 s.",
      "{\"type\":\"object\",\"properties\":{"
      "\"text\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":2000,\"description\":\"One line; shown up to 200 characters\"},"
      "\"attention\":{\"type\":\"boolean\",\"description\":\"Also flash the taskbar button (default false)\"}},"
      "\"required\":[\"text\"],\"additionalProperties\":false}",
      tool_notify, 0 },
    { "panel_show",
      "Bring a panel of the app's side area forward for the user: the browser, the Changes panel (the active chat's "
      "changed files), the Files browser, or the terminal.",
      "{\"type\":\"object\",\"properties\":{\"panel\":{\"type\":\"string\",\"enum\":[\"browser\",\"changes\",\"files\",\"terminal\"]}},"
      "\"required\":[\"panel\"],\"additionalProperties\":false}",
      tool_panel_show, 0 },
};

ADE_MCP_TOOLS(ui, TOOLS, 0,
              "chat_changes lists / diffs the files a chat changed (chat_changes_revert, chat_changes_show for the "
              "user); open_file shows the user a document or image, notify a short message, panel_show a side panel.")

// ---- shared -------------------------------------------------------------------------------------------------

// [UI] The chat named by "chat" (default: the caller's own), when the caller may read it. False (error set) otherwise.
static bool target_chat(AdeReq* r, const AdeCaller* c, char project[20], char id[32], i32* open) {
    const char* ref = ade_str(r, "chat");
    if (!ref[0]) {
        if (!c->s) return ade_errorf(r, "Give the chat as \"<project>/<session id>\" (chat_list shows them).");
        str_copy(project, 20, c->project);
        str_copy(id, 32, c->id);
        *open = sessui_find_open(project, id);
        return true;
    }
    if (!ade_find_chat(r, ref, project, id, open)) return false;
    if (!ade_chat_readable(c, project, id))
        return ade_errorf(r, "Not allowed: %s/%s is not yours to read (only your own chat, chats you started, chats in "
                             "your folders, or anything in full mode).", project, id);
    return true;
}

// [UI] The open session of a target chat; null (error set) when it isn't open.
static AgentSession* open_session(AdeReq* r, const char* project, const char* id, i32 open) {
    if (open >= 0 && (u32)open < g_sessions.count) return g_sessions.open[open].s;
    ade_errorf(r, "%s/%s is not open (its file history is read from the open chat): open it first (chat_update with "
                  "open: true).", project, id);
    return nullptr;
}

// [UI] Loads the changed files of an open chat as the Changes panel lists them.
static void load_changes(const char* project, const char* id, AgentSession* s, Vec<ChangeFile>* out) {
    char root[PATH_CAP];
    const bool has_root = state_session_root(project, id, false, root, sizeof(root));
    changes_load(s, has_root ? root : nullptr, out);
}

// [UI] Whether the caller may change `path`: full mode, or the path inside its folders in a mode that edits files
// there (ask mode included: the tool is MCP_TOOL_EDITS, so the user approved this call).
static bool may_edit(const AdeCaller* c, const char* project, const char* id, const char* path, char* why, u32 cap) {
    const u8 mode = c->scope.d.mode;
    if (mode == PERM_FULL) return true;
    if (mode < PERM_ASK || mode >= PERM_MODE_COUNT) {
        snprintf(why, cap, "changing files isn't allowed in %s mode", perm_mode_name(mode < PERM_MODE_COUNT ? mode : (u8)PERM_PLAN));
        return false;
    }
    if (ade_in_caller_folders(c, project, id, path)) return true;
    snprintf(why, cap, "%.300s is outside your session's folders (only full mode changes files anywhere)", path);
    return false;
}

static const char* change_tag(const ChangeFile* f) {
    return !f->existed ? "created" : !f->exists ? "deleted" : "modified";
}

// ---- chat_changes -------------------------------------------------------------------------------------------

namespace {
struct ChangesReq {
    Vec<ChangeFile> files;
    Vec<u8> hidden;             // per file: another chat's file outside the caller's folders (no content shown)
    char ref[ADE_REF_CAP];
};
}  // namespace

static void changes_ui(AdeReq* r) {
    ChangesReq* q = (ChangesReq*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    char project[20], id[32];
    i32 open;
    if (!target_chat(r, &c, project, id, &open)) return;
    AgentSession* s = open_session(r, project, id, open);
    if (!s) return;
    snprintf(q->ref, sizeof(q->ref), "%s/%s", project, id);
    load_changes(project, id, s, &q->files);
    // Reading a chat gives its messages, not the files it touched elsewhere (e.g. ones the user approved outside
    // the project): another chat's diffs only for files inside the caller's own folders, unless full mode.
    const bool own = c.s && !strcmp(project, c.project) && !strcmp(id, c.id);
    for (u32 i = 0; i < q->files.count; ++i) {
        const char* path = q->files.data[i].path;
        u8* h = vec_push(&q->hidden);
        if (h) *h = !own && c.scope.d.mode != PERM_FULL && (path_is_network_form(path) || !ade_in_caller_folders(&c, project, id, path));
    }
}

static bool hidden_file(const ChangesReq* q, u32 i) { return i >= q->hidden.count || q->hidden.data[i]; }

static void list_files(AdeReq* r, const ChangesReq* q) {
    u32 add = 0, del = 0;
    for (u32 i = 0; i < q->files.count; ++i) {
        add += q->files.data[i].added;
        del += q->files.data[i].deleted;
    }
    ade_printf(r, "%u file%s changed in %s (+%u / -%u lines):\n", q->files.count, q->files.count == 1 ? "" : "s", q->ref, add, del);
    for (u32 i = 0; i < q->files.count && i < UI_LIST_MAX; ++i) {
        const ChangeFile* f = &q->files.data[i];
        ade_printf(r, "- %s (%s", f->rel, change_tag(f));
        if (f->binary) ade_printf(r, ", binary");
        else if (f->too_big) ade_printf(r, ", too big to diff");
        else ade_printf(r, ", +%u -%u", f->added, f->deleted);
        if (!f->known) ade_printf(r, ", original not recorded: can't revert");
        ade_printf(r, ")\n");
    }
    if (q->files.count > UI_LIST_MAX) ade_printf(r, "(%u more)\n", q->files.count - UI_LIST_MAX);
}

// One file's diff within `*budget` characters (lowered by what was written). False when nothing more fits.
static bool diff_file(AdeReq* r, const ChangeFile* f, bool hidden, u32* budget) {
    const u32 before = r->text.count;
    if (hidden) {
        ade_printf(r, "%s: %s, outside your session's folders: content not shown\n", f->rel, change_tag(f));
    } else if (f->binary || f->too_big) {
        ade_printf(r, "%s: %s, %s: no diff\n", f->rel, change_tag(f), f->binary ? "binary" : "too big");
    } else {
        bool cut = false;
        if (!f->known) ade_printf(r, "(%s: its content before the chat wasn't recorded: shown as new)\n", f->rel);
        if (!show_diff_text(f->rel, f->before, f->before_len, f->existed, f->after, f->after_len, f->exists, *budget, &r->text, &cut))
            ade_printf(r, "(out of memory)\n");
    }
    const u32 used = r->text.count - before;
    *budget = used < *budget ? *budget - used : 0;
    return *budget > 0;
}

static void tool_changes(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ChangesReq q = {};
    r.data = &q;
    const char* action = ade_str(&r, "action");
    const bool diff = !strcmp(action, "diff");
    if (action[0] && !diff && strcmp(action, "list")) {
        ade_errorf(&r, "Unknown action \"%.40s\": list or diff.", action);
    } else if (ade_run(&r, changes_ui)) {
        const char* path = ade_str(&r, "path");
        i64 max = ade_int(&r, "max_chars", UI_DIFF_DEFAULT);
        if (max < 1000) max = 1000;
        if (max > 200000) max = 200000;
        u32 budget = (u32)max;
        const i32 one = path[0] ? changes_find(q.files.data, q.files.count, path) : -1;
        if (path[0] && one < 0) {
            ade_errorf(&r, "\"%.300s\" is not among the files %s changed (chat_changes lists them).", path, q.ref);
        } else if (!q.files.count) {
            ade_printf(&r, "%s has changed no files.", q.ref);
        } else if (!diff) {
            list_files(&r, &q);
        } else if (one >= 0) {
            diff_file(&r, &q.files.data[one], hidden_file(&q, (u32)one), &budget);
        } else {
            for (u32 i = 0; i < q.files.count; ++i)
                if (!diff_file(&r, &q.files.data[i], hidden_file(&q, i), &budget)) {
                    if (i + 1 < q.files.count) ade_printf(&r, "(%u more files not shown: raise max_chars or diff one path)\n", q.files.count - i - 1);
                    break;
                }
        }
    }
    changes_free(&q.files);
    vec_free(&q.hidden);
    ade_finish(&r, out);
}

// ---- chat_changes_revert ------------------------------------------------------------------------------------

static void revert_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    char project[20], id[32];
    i32 open;
    if (!target_chat(r, &c, project, id, &open)) return;
    AgentSession* s = open_session(r, project, id, open);
    if (!s) return;
    Vec<ChangeFile> files = {};
    load_changes(project, id, s, &files);
    const char* path = ade_str(r, "path");
    const i32 k = changes_find(files.data, files.count, path);
    char why[512];
    if (k < 0) {
        ade_errorf(r, "\"%.300s\" is not among the files %s/%s changed (chat_changes lists them).", path, project, id);
    } else if (!files.data[k].known) {
        ade_errorf(r, "%s's content before the chat wasn't recorded: it can't be reverted.", files.data[k].rel);
    } else if (!may_edit(&c, project, id, files.data[k].path, why, sizeof(why))) {
        ade_errorf(r, "Not allowed: %s. Ask the user (the Changes panel has Revert file).", why);
    } else if (!changes_revert_file(&files.data[k])) {
        ade_errorf(r, "Couldn't revert %s (in use or read-only?).", files.data[k].rel);
    } else {
        const ChangeFile* f = &files.data[k];
        ade_printf(r, f->existed ? "Restored %s to its content before the chat (+%u / -%u lines undone)."
                                 : "Deleted %s (it didn't exist before the chat).", f->rel, f->added, f->deleted);
        changes_reload();
    }
    changes_free(&files);
}

static void tool_changes_revert(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, revert_ui);
    ade_finish(&r, out);
}

// ---- chat_changes_show --------------------------------------------------------------------------------------

static void show_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    char project[20], id[32];
    i32 open;
    if (!target_chat(r, &c, project, id, &open)) return;
    AgentSession* s = state_open_session(project, id, true);
    if (!s) {
        ade_errorf(r, "Couldn't open %s/%s (too many chats open?).", project, id);
        return;
    }
    const char* path = ade_str(r, "path");
    char sel[1024] = "";
    if (path[0]) {
        Vec<ChangeFile> files = {};
        load_changes(project, id, s, &files);
        const i32 k = changes_find(files.data, files.count, path);
        if (k >= 0) str_copy(sel, sizeof(sel), files.data[k].path);
        changes_free(&files);
        if (k < 0) ade_printf(r, "\"%.300s\" is not among its changed files: ", path);
    }
    changes_show(sel);
    ade_printf(r, "Showing the changes of %s/%s to the user%s.", project, id, sel[0] ? " with the file selected" : "");
}

static void tool_changes_show(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, show_ui);
    ade_finish(&r, out);
}

// ---- open_file ----------------------------------------------------------------------------------------------

namespace {
struct OpenReq {
    char path[PATH_CAP];
    u8 kind;                // ShowKind
    u32 line;               // 1-based line of interest (0 = none)
    Vec<char> b64;          // SHOW_IMAGE: the image
    bool opened;
    bool in_editor;
};
}  // namespace

// [UI] Resolves and checks the path. Nothing touches the file system before the path is known to be local.
static void open_check_ui(AdeReq* r) {
    OpenReq* q = (OpenReq*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    const char* raw = ade_str(r, "path");
    if (path_is_network_form(raw)) {
        ade_errorf(r, "Not allowed: network and device paths (\\\\host\\..., \\\\?\\...) are never opened.");
        return;
    }
    const bool rel = !path_is_absolute(raw);
    if (rel && !c.scope.d.root_count) {
        ade_errorf(r, "Give an absolute path (your session has no working folder).");
        return;
    }
    char full[PATH_CAP];
    if (!path_resolve(rel ? c.scope.d.roots[0] : "C:\\", raw, full, sizeof(full)) || path_is_network_form(full) || !path_abs_safe(full)) {
        ade_errorf(r, "\"%.300s\" is not a local file path that can be opened safely.", raw);
        return;
    }
    if (path_may_be_remote(full)) {
        ade_errorf(r, "Not allowed: %.300s is on a network drive.", full);
        return;
    }
    q->kind = show_file_kind(full);
    if (q->kind == SHOW_REFUSE) {
        ade_errorf(r, "Not allowed: %.300s is not a document, source text or image type (programs, scripts, shortcuts, "
                      "web pages and unknown types are never opened).", full);
        return;
    }
    // The real location (links and 8.3 short names resolved): the shell picks the handler from it, so the checks
    // above run again on it and it is what gets opened.
    char real[PATH_CAP];
    bool found = false;
    if (c.scope.d.mode != PERM_FULL) {
        for (u32 i = 0; i < c.scope.d.root_count && !found; ++i)
            found = path_inside(full, c.scope.d.roots[i]) && fs_confine(c.scope.d.roots[i], full, real, sizeof(real));
        if (!found) {
            ade_errorf(r, "Not allowed: %.300s is outside your session's folders (only full mode opens files anywhere).", full);
            return;
        }
    } else if (!fs_real_path(full, real, sizeof(real))) {
        ade_errorf(r, "%.300s does not exist.", full);
        return;
    }
    if (path_is_network_form(real) || !path_abs_safe(real) || path_may_be_remote(real) || show_file_kind(real) != q->kind) {
        ade_errorf(r, "Not allowed: %.300s is really %.300s, which isn't opened.", full, real);
        return;
    }
    if (!path_is_file(real)) {
        ade_errorf(r, path_is_dir(real) ? "%.300s is a folder." : "%.300s does not exist.", full);
        return;
    }
    str_copy(q->path, sizeof(q->path), real);
}

static const char* file_name(const char* path) {
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

static void open_show_ui(AdeReq* r) {
    OpenReq* q = (OpenReq*)r->data;
    if (q->b64.count) {
        image_viewer_open(q->b64.data, file_name(q->path));
        q->opened = true;
    } else if (editor_supports_file(q->path) && editor_open_file(q->path, q->line)) {
        q->opened = true;
        q->in_editor = true;
    } else {
        q->opened = shell_open(q->path);
    }
}

static void tool_open_file(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    OpenReq q = {};
    if (ade_has(&r, "line")) {
        const i64 l = ade_int(&r, "line", 0);
        if (l > 0) q.line = l > 0xFFFFFFFFLL ? 0xFFFFFFFFu : (u32)l;
    }
    r.data = &q;
    if (ade_run(&r, open_check_ui)) {
        if (q.kind == SHOW_IMAGE) {     // read here, not on the UI thread; not a decodable image: its default program
            Vec<char> bytes = {};
            char err[160];
            if (fs_read(q.path, &bytes, UI_IMAGE_MAX, err, sizeof(err))) {
                const char* mime = media_sniff(bytes.data, bytes.count);
                if (mime && !strncmp(mime, "image/", 6)) base64_encode(bytes.data, bytes.count, &q.b64);
            }
            vec_free(&bytes);
        }
        if (ade_run(&r, open_show_ui)) {
            if (!q.opened) {
                ade_errorf(&r, "No program is set to open %s.", file_name(q.path));
            } else if (q.in_editor) {
                if (q.line > 0) ade_printf(&r, "Opened %s at line %u in Overseer's editor.", q.path, q.line);
                else ade_printf(&r, "Opened %s in Overseer's editor.", q.path);
            } else {
                ade_printf(&r, "Opened %s %s.", q.path, q.b64.count ? "in the app's image viewer" : "in its default program");
                if (ade_has(&r, "line") && !q.b64.count)
                    ade_printf(&r, " The program doesn't take a line: tell the user to look at line %lld.", (long long)ade_int(&r, "line", 1));
            }
        }
    }
    vec_free(&q.b64);
    ade_finish(&r, out);
}

// ---- notify -------------------------------------------------------------------------------------------------

namespace {
struct NotifyRate {
    char token[MCP_CALLER_CAP];     // "" = unknown callers (they share one slot)
    f64 last;
};
constexpr u32 NOTIFY_RATE_SLOTS = 32;
}  // namespace

static NotifyRate s_rate[NOTIFY_RATE_SLOTS];       // [UI]

// [UI] True (and noted) when the caller may notify now; else *wait = seconds left.
static bool rate_ok(const char* token, f64* wait) {
    const f64 now = timer_now();
    NotifyRate* slot = nullptr;
    NotifyRate* oldest = &s_rate[0];
    for (u32 i = 0; i < NOTIFY_RATE_SLOTS && !slot; ++i) {
        if (s_rate[i].last != 0.0 && !strcmp(s_rate[i].token, token)) slot = &s_rate[i];
        else if (s_rate[i].last < oldest->last) oldest = &s_rate[i];
    }
    if (slot && now - slot->last < UI_NOTIFY_GAP) {
        *wait = UI_NOTIFY_GAP - (now - slot->last);
        return false;
    }
    if (!slot) {
        slot = oldest;          // a free slot (last 0) or the least recent caller
        str_copy(slot->token, sizeof(slot->token), token);
    }
    slot->last = now;
    return true;
}

static void notify_ui(AdeReq* r) {
    char text[UI_NOTIFY_MAX + 8];
    if (!show_one_line(ade_str(r, "text"), UI_NOTIFY_MAX, text, sizeof(text))) {
        ade_errorf(r, "Give a non-empty text.");
        return;
    }
    AdeCaller c;
    ade_caller(r, &c);
    f64 wait = 0;
    if (!rate_ok(c.s ? r->token : "", &wait)) {
        ade_errorf(r, "Not shown: at most one notification per %.0f s (next one in %.1f s).", UI_NOTIFY_GAP, wait);
        return;
    }
    char title[UI_NOTIFY_TITLE_MAX + 8] = "";
    if (c.s) {
        sess_lock_read(c.s);
        const SessionHeader* h = sess_header(c.s);
        show_one_line(h ? h->title : "", UI_NOTIFY_TITLE_MAX, title, sizeof(title));
        sess_unlock_read(c.s);
    }
    char line[UI_NOTIFY_MAX + UI_NOTIFY_TITLE_MAX + 32];
    snprintf(line, sizeof(line), "%s: %s", title[0] ? title : c.s ? "Untitled chat" : "An agent", text);
    toast_show(line, nullptr);
    const bool flashed = ade_bool(r, "attention", false) && !app_window_active();
    if (flashed) notify_flash();
    ade_printf(r, "Shown to the user%s.", flashed ? " (taskbar button flashing)" : "");
}

static void tool_notify(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, notify_ui);
    ade_finish(&r, out);
}

// ---- panel_show ---------------------------------------------------------------------------------------------

static void panel_ui(AdeReq* r) {
    static const char* const NAMES[][2] = {
        { "browser", "Browser" }, { "changes", "Changes" }, { "files", "Files" }, { "terminal", "Terminal" },
    };
    const char* want = ade_str(r, "panel");
    for (const auto& n : NAMES)
        if (!strcmp(want, n[0])) {
            if (!panel_find(n[1])) {
                ade_errorf(r, "The %s panel is not available.", n[0]);
                return;
            }
            panel_focus(n[1]);
            ade_printf(r, "The %s panel is in front.", n[0]);
            return;
        }
    ade_errorf(r, "Unknown panel \"%.40s\": browser, changes, files or terminal.", want);
}

static void tool_panel_show(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, panel_ui);
    ade_finish(&r, out);
}
