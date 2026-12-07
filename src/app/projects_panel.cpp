// The "Projects" panel (app/projects_panel.h): search box + Add project, the pinned Chats group (project-less
// chats, project/chats.h), then the projects (last used first), each a fold with its sessions. Rows are drawn with
// the draw list over invisible buttons, like the chat rows. Session rows drag onto another group (its header or one
// of its rows) to move there.
#include "app/projects_panel.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/notify.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/theme.h"
#include "app/toast.h"
#include "app/ui_widgets.h"
#include "app/worktree_clean_ui.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <string.h>

static char s_query[128];
static Vec<char> s_open_ids;            // expanded projects: NUL-separated ids
static bool s_pinned_open = true, s_archived_open;
static bool s_chats_all;                // the Chats group shows all its chats, not just the newest few
static bool s_folds_loaded;             // layout.ini had our section: no first-frame defaults
static bool s_first_frame = true;
static u32 s_seen_sessions = ~0u;       // g_sessions.count last frame (new / closed sessions refresh the lists)
static char s_menu_project[PROJECT_ID_LEN];
static SessionHeader s_menu_session;
static bool s_open_prj_menu, s_open_sess_menu;     // OpenPopup after the rows (same ID scope as BeginPopup)

// ---- expand state --------------------------------------------------------------------------------------

static i32 find_open(const char* id) {
    for (u32 i = 0; i < s_open_ids.count;) {
        const char* e = s_open_ids.data + i;
        if (!strcmp(e, id)) return (i32)i;
        i += (u32)strlen(e) + 1;
    }
    return -1;
}

static bool is_expanded(const char* id) { return find_open(id) >= 0; }

static void set_expanded(const char* id, bool open) {
    const i32 at = find_open(id);
    if (open && at < 0) {
        vec_append(&s_open_ids, id, (u32)strlen(id) + 1);
        ImGui::MarkIniSettingsDirty();
    }
    if (!open && at >= 0) {
        const u32 n = (u32)strlen(id) + 1;
        memmove(s_open_ids.data + at, s_open_ids.data + at + n, s_open_ids.count - (u32)at - n);
        s_open_ids.count -= n;
        ImGui::MarkIniSettingsDirty();
    }
}

static void toggle_fold(bool* open) {
    *open = !*open;
    ImGui::MarkIniSettingsDirty();
}

// Fold states live in layout.ini beside the shell layout (none with --ini none):
//   [AdeProjects][Folds]  Open=<project id | chats> repeated, Pinned=0|1, Archived=0|1, ChatsAll=0|1
static void* folds_ini_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
    if (strcmp(name, "Folds")) return nullptr;
    s_open_ids.count = 0;
    s_folds_loaded = true;
    return (void*)&s_open_ids;
}

static void folds_ini_line(ImGuiContext*, ImGuiSettingsHandler*, void*, const char* line) {
    int v;
    if (!strncmp(line, "Open=", 5)) {
        const char* id = line + 5;
        const u32 n = (u32)strcspn(id, "\r\n");
        if (n && n < PROJECT_ID_LEN && s_open_ids.count < 64 * PROJECT_ID_LEN) {
            char buf[PROJECT_ID_LEN];
            memcpy(buf, id, n);
            buf[n] = 0;
            set_expanded(buf, true);
        }
    } else if (sscanf(line, "Pinned=%d", &v) == 1) s_pinned_open = v != 0;
    else if (sscanf(line, "Archived=%d", &v) == 1) s_archived_open = v != 0;
    else if (sscanf(line, "ChatsAll=%d", &v) == 1) s_chats_all = v != 0;
}

static void folds_ini_write(ImGuiContext*, ImGuiSettingsHandler* h, ImGuiTextBuffer* buf) {
    buf->appendf("[%s][Folds]\n", h->TypeName);
    for (u32 i = 0; i < s_open_ids.count;) {          // only groups that still exist
        const char* id = s_open_ids.data + i;
        if (chats_is(id) || projects_find(&g_projects, id)) buf->appendf("Open=%s\n", id);
        i += (u32)strlen(id) + 1;
    }
    buf->appendf("Pinned=%d\nArchived=%d\nChatsAll=%d\n\n", s_pinned_open, s_archived_open, s_chats_all);
}

APP_HOOK(prj_folds_init, HOOK_INIT) {      // before the first frame reads the ini
    ImGuiSettingsHandler h;
    h.TypeName = "AdeProjects";
    h.TypeHash = ImHashStr("AdeProjects");
    h.ReadOpenFn = folds_ini_open;
    h.ReadLineFn = folds_ini_line;
    h.WriteAllFn = folds_ini_write;
    ImGui::AddSettingsHandler(&h);
}

// ---- row drawing ---------------------------------------------------------------------------------------

// Draws text cut with an ellipsis to fit max_x. True when cut.
static bool text_clip(ImDrawList* dl, ImFont* f, f32 size, ImVec2 at, ImU32 col, const char* s, f32 max_x) {
    const f32 w = text_width(f, size, s, nullptr);
    if (at.x + w <= max_x) {
        dl->AddText(f, size, at, col, s);
        return false;
    }
    const f32 ell = text_width(f, size, "\xE2\x80\xA6", nullptr);
    ImFontBaked* bk = f->GetFontBaked(size);
    const char* p = s;
    const char* end = s + strlen(s);
    f32 acc = 0.0f;
    while (p < end) {
        unsigned c;
        int k = ImTextCharFromUtf8(&c, p, end);
        if (k < 1) k = 1;
        const f32 adv = bk->GetCharAdvance((ImWchar)c);
        if (at.x + acc + adv > max_x - ell) break;
        acc += adv;
        p += k;
    }
    dl->AddText(f, size, at, col, s, p);
    dl->AddText(f, size, ImVec2(at.x + acc, at.y), col, "\xE2\x80\xA6");
    return true;
}

// Mouse over a row's rect (a..b) in this window, also while one of its hover buttons is held. Not plain
// IsWindowHovered() / IsItemHovered(): both turn false while an item is active, and the row's overlapped
// InvisibleButton is not "hovered" under its own buttons, so the buttons vanished on the frame they were pressed
// and the click never landed. Only an item of another window held with the mouse (a drag) hides the buttons.
static bool row_hovered(ImVec2 a, ImVec2 b) {
    if (ImGui::IsDragDropActive()) return false;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.ActiveId && g.ActiveIdWindow != ImGui::GetCurrentWindowRead() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) return false;
    return ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(a, b);
}

// ---- drag a session to another group ---------------------------------------------------------------------

static constexpr const char* DRAG_SESSION = "ade_session";
namespace {
struct MoveReq {
    char from[PROJECT_ID_LEN];
    char id[SESSION_ID_CAP];
    char to[PROJECT_ID_LEN];
    char title[96];             // for the toast
    bool undo;                  // moving back: no new toast
};
}  // namespace

static MoveReq s_move_req;
static bool s_move_pending;
static char s_drop_tip[256];        // tooltip for a valid drop target this frame (drawn after rows so LastItemData stays intact)

static void short_title(char* out, u32 cap, const char* title);

void prj_move_session(const char* project_id, const char* session_id, const char* title, const char* to_project) {
    s_move_req = {};
    str_copy(s_move_req.from, sizeof(s_move_req.from), project_id);
    str_copy(s_move_req.id, sizeof(s_move_req.id), session_id);
    str_copy(s_move_req.to, sizeof(s_move_req.to), to_project);
    short_title(s_move_req.title, sizeof(s_move_req.title), title);
    s_move_pending = true;
}

static void undo_move(const void* data) {
    const MoveReq* r = (const MoveReq*)data;
    prj_move_session(r->to, r->id, r->title, r->from);
    s_move_req.undo = true;
}

// The last item (a session row) drags that session; no preview tooltip until hovering another group's drop target.
static void drag_source(const char* project_id, const char* session_id, const char* title) {
    if (!ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) return;
    MoveReq d = {};
    str_copy(d.from, sizeof(d.from), project_id);
    str_copy(d.id, sizeof(d.id), session_id);
    short_title(d.title, sizeof(d.title), title);
    ImGui::SetDragDropPayload(DRAG_SESSION, &d, sizeof(d), ImGuiCond_Once);
    ImGui::EndDragDropSource();
}

// The last item (a group header or one of its rows) takes a session dragged from another group.
static void drop_target(const char* project_id) {
    if (!ImGui::BeginDragDropTarget()) return;
    const ImGuiPayload* peek = ImGui::AcceptDragDropPayload(DRAG_SESSION, ImGuiDragDropFlags_AcceptPeekOnly);
    const MoveReq* d = peek && peek->DataSize == (int)sizeof(MoveReq) ? (const MoveReq*)peek->Data : nullptr;
    if (d && strcmp(d->from, project_id)) {
        const ImGuiPayload* got = ImGui::AcceptDragDropPayload(DRAG_SESSION, ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), col32(g_pal.primary),
                                            ImGui::GetStyle().FrameRounding, px(2.0f));
        if (got && got->IsDelivery()) prj_move_session(d->from, d->id, d->title, project_id);
        else snprintf(s_drop_tip, sizeof(s_drop_tip), "Move \xE2\x80\x9C%s\xE2\x80\x9D to %s", d->title, state_project_name(project_id));
    }
    ImGui::EndDragDropTarget();
}

static void apply_move() {
    if (!s_move_pending) return;
    s_move_pending = false;
    const MoveReq r = s_move_req;
    char why[160];
    if (!state_move_session(r.from, r.id, r.to, why, sizeof(why))) {
        char text[256];
        snprintf(text, sizeof(text), "Couldn't move \xE2\x80\x9C%s\xE2\x80\x9D: %s", r.title, why);
        sessui_flash(text, true);
        return;
    }
    prj_sessions_invalidate(r.from);
    prj_sessions_invalidate(r.to);
    set_expanded(r.to, true);
    if (r.undo) return;
    char text[256];
    snprintf(text, sizeof(text), "Moved \xE2\x80\x9C%s\xE2\x80\x9D to %s", r.title, state_project_name(r.to));
    toast_show(text, undo_move, &r, sizeof(r));
}

// Header row of a project or of the Chats group (p = null). Returns true when clicked (toggles the fold).
static bool group_row(const char* id, const char* name, const Project* p, bool expanded, u32 session_count) {
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight() + 2);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool chats = !p;
    ImGui::PushID(id);
    ImGui::SetNextItemAllowOverlap();
    const bool clicked = ImGui::InvisibleButton("##prj", ImVec2(w, h));
    drop_target(id);
    const bool hov = row_hovered(a, ImVec2(a.x + w, a.y + h));       // the row or its "+" button
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        str_copy(s_menu_project, sizeof(s_menu_project), id);
        s_open_prj_menu = true;
    }
    if (chats) ui_item_tooltip("Conversations without a project folder. Each chat works in its own private scratch folder.");
    if (p && p->root_count) {
        if (ui_begin_item_tooltip()) {
            for (u32 i = 0; i < p->root_count; ++i) ImGui::TextUnformatted(p->roots[i]);
            ui_end_tooltip();
        }
    }
    if (hov) ui_hot_rect(dl, a, ImVec2(a.x + w, a.y + h));         // no hover box: the row lights up
    const ImU32 dim = col32(g_pal.on_surface_variant);
    const f32 cy = a.y + h * 0.5f;
    ui_icon(dl, ImVec2(a.x + px(fs * 0.55f), cy), expanded ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(fs * 0.62f), dim);
    const char* icon = chats ? ICON_CHAT : expanded ? ICON_FOLDER_OPEN : ICON_FOLDER;
    ui_icon(dl, ImVec2(a.x + px(fs * 1.65f), cy), icon, fs, col32(g_pal.primary, 0.9f));
    const f32 tx = a.x + px(fs * 2.5f);
    const f32 right = a.x + w - (hov ? h : px(fs * 0.4f));
    char count[16];
    snprintf(count, sizeof(count), "%u", session_count);
    const f32 cw = session_count ? text_width(g_fonts.regular, fs * 0.86f, count, nullptr) : 0.0f;
    text_clip(dl, g_fonts.bold, fs, ImVec2(tx, a.y + px((h - fs) * 0.5f)), col32(g_pal.on_surface), name, right - cw - px(fs * 0.6f));
    if (session_count && !hov) dl->AddText(g_fonts.regular, px(fs * 0.86f), ImVec2(right - cw, a.y + px((h - fs * 0.86f) * 0.5f)), dim, count);
    if (hov) {
        const f32 bs = px(h * 0.8f);
        ImGui::SetCursorScreenPos(ImVec2(a.x + w - bs - px((h - bs) * 0.5f), a.y + px((h - bs) * 0.5f)));
        if (ui_icon_button("##new", ICON_ADD, chats ? "New chat (Ctrl+N)" : "New session in this project", bs) && !state_new_session(id))
            sessui_flash(chats ? "Couldn't create the chat." : "Couldn't create the session.", true);
    }
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h + st.ItemSpacing.y * 0.25f));
    ImGui::PopID();
    return clicked;
}

// Pin / archive requests from the rows, applied after drawing (changing a session refreshes the lists being drawn).
// Archiving closes the session's tab (state_close_tab: a running turn goes on) and shows a toast whose Undo puts the
// old flags back (a pinned session is pinned again) and reopens the tab. A session with background tasks running
// asks first whether to stop them (else they end with it) or keep them running (it stays open without a tab until
// they end).
namespace {
enum TabState : u8 { TAB_NONE, TAB_OPEN, TAB_ACTIVE };
enum TasksChoice : u8 { TASKS_ASK, TASKS_STOP, TASKS_KEEP };
struct FlagReq {
    char project[PROJECT_ID_LEN];
    char id[SESSION_ID_CAP];
    char title[96];             // for the toast
    u8 old_flags, flags;
    u8 reopen;                  // TabState to give back (undo of an archive)
    u8 had_tab;                 // TabState when archived (kept for the undo)
    u8 tasks;                   // TasksChoice for its running background tasks
};
}  // namespace

static FlagReq s_flag_req;
static bool s_flag_pending;
static FlagReq s_ask_req;               // the archive waiting for the background tasks dialog
static bool s_ask_open_now;

// A title cut to fit `cap` on a UTF-8 boundary, with "…" when cut.
static void short_title(char* out, u32 cap, const char* title) {
    if (!title || !title[0]) title = "Untitled";
    u32 n = (u32)strlen(title);
    if (n < cap) {
        memcpy(out, title, n + 1);
        return;
    }
    n = cap - 4;                                            // room for "…" + NUL
    while (n > 0 && ((u8)title[n] & 0xC0) == 0x80) --n;     // not inside a code point
    memcpy(out, title, n);
    memcpy(out + n, "\xE2\x80\xA6", 4);
}

static void queue_flags(const char* project_id, const char* id, const char* title, u8 old_flags, u8 flags, u8 reopen = TAB_NONE) {
    s_flag_pending = true;
    s_flag_req.reopen = reopen;
    s_flag_req.had_tab = TAB_NONE;
    s_flag_req.tasks = TASKS_ASK;
    str_copy(s_flag_req.project, sizeof(s_flag_req.project), project_id);
    str_copy(s_flag_req.id, sizeof(s_flag_req.id), id);
    short_title(s_flag_req.title, sizeof(s_flag_req.title), title);
    s_flag_req.old_flags = old_flags;
    s_flag_req.flags = flags;
}

static void undo_flags(const void* data) {
    const FlagReq* r = (const FlagReq*)data;
    queue_flags(r->project, r->id, r->title, r->flags, r->old_flags, r->had_tab);
}

// The undo of an archive gives the tab back (reopening the session when it was closed meanwhile).
static void reopen_tab(const FlagReq& r) {
    const i32 open = sessui_find_open(r.project, r.id);
    if (open >= 0 && r.reopen == TAB_OPEN) state_show_tab(open);
    else if (!state_open_session(r.project, r.id, r.reopen == TAB_ACTIVE)) sessui_flash("Couldn't reopen the session.", true);
}

static void apply_flags() {
    if (!s_flag_pending) return;
    s_flag_pending = false;
    FlagReq& r = s_flag_req;
    const i32 open = sessui_find_open(r.project, r.id);
    const bool archiving = (r.flags & SESSION_ARCHIVED) && !(r.old_flags & SESSION_ARCHIVED);
    if (archiving && r.tasks == TASKS_ASK && open >= 0 && sess_bg_running(g_sessions.open[open].s)) {
        s_ask_req = r;
        s_ask_open_now = true;
        return;
    }
    bool ok = true;
    if (open >= 0) sess_set_flags(g_sessions.open[open].s, r.flags);
    else ok = session_set_flags(r.project, r.id, r.flags);
    prj_sessions_invalidate(r.project);
    if (!ok) {
        sessui_flash("Couldn't update the session.", true);
        return;
    }
    if (r.reopen != TAB_NONE) reopen_tab(r);
    if (archiving) {
        if (open >= 0) {
            OpenSession* o = &g_sessions.open[open];
            if (r.tasks == TASKS_STOP) sess_bg_stop_all(o->s);   // the harness agent's end with the session
            if (!o->background) r.had_tab = open == g_sessions.active ? TAB_ACTIVE : TAB_OPEN;
            if (!o->background || r.tasks == TASKS_KEEP) state_close_tab(open, r.tasks == TASKS_KEEP);
        }
        const char* tail = r.tasks == TASKS_STOP ? ", background tasks stopped" : r.tasks == TASKS_KEEP ? ", background tasks keep running" : "";
        char text[200];
        snprintf(text, sizeof(text), "Archived \xE2\x80\x9C%s\xE2\x80\x9D%s", r.title, tail);
        toast_show(text, undo_flags, &r, sizeof(r));
    }
}

// The question before archiving a session whose background tasks run: stop them, keep them running, or cancel.
static void archive_tasks_dialog() {
    static const char* const ID = "Background tasks running";
    if (s_ask_open_now) {
        ImGui::OpenPopup(ID);
        s_ask_open_now = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(ID, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const i32 open = sessui_find_open(s_ask_req.project, s_ask_req.id);
    constexpr u32 LISTED = 5;
    AgentSession* s = open >= 0 ? g_sessions.open[open].s : nullptr;
    BgJobInfo rows[LISTED];                     // running ones come first
    const u32 n = s ? sess_bg_list(s, rows, LISTED, nullptr) : 0;
    const u32 running = s ? sess_bg_running(s) : 0;
    const f32 wrap = px(ImGui::GetFontSize() * 30);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::Text("\xE2\x80\x9C%s\xE2\x80\x9D has %u background task%s running. Stop %s before archiving?", s_ask_req.title, running,
                running == 1 ? "" : "s", running == 1 ? "it" : "them");
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
    for (u32 i = 0; i < n && rows[i].state == BGJ_RUNNING; ++i)
        ImGui::BulletText("%s", rows[i].description[0] ? rows[i].description : rows[i].command);
    if (running > LISTED) ImGui::Text("and %u more", running - LISTED);
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    u8 choice = TASKS_ASK;
    if (ui_button("Stop and archive", UI_BTN_DANGER)) choice = TASKS_STOP;
    ImGui::SameLine();
    if (ui_button("Archive, keep running")) choice = TASKS_KEEP;
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (choice != TASKS_ASK || !running) {      // none left running: archive as usual
        s_flag_req = s_ask_req;
        s_flag_req.tasks = choice;
        s_flag_pending = true;
    }
    if (choice != TASKS_ASK || !running || cancel) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void prj_set_session_flags(const char* project_id, const SessionHeader* h, u8 flags) { queue_flags(project_id, h->id, h->title, h->flags, flags); }

// `drop_here`: drawn inside its project's group (not Pinned / Archived), so dropping a session on it moves it there.
static void session_row(const char* project_id, const SessionHeader* hdr, u64 now, bool drop_here) {
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const i32 open = sessui_find_open(project_id, hdr->id);
    const bool active = open >= 0 && open == g_sessions.active;
    char title[256];
    str_copy(title, sizeof(title), hdr->title);
    u8 badge = BADGE_NONE;
    bool attention = false;
    if (open >= 0) {
        AgentSession* s = g_sessions.open[open].s;
        sess_lock_read(s);
        if (const SessionHeader* live = sess_header(s)) str_copy(title, sizeof(title), live->title);
        const SessStatus* ss = sess_status(s);
        badge = ss ? sessui_badge_of(ss->state) : (u8)BADGE_NONE;
        sess_unlock_read(s);
        attention = notify_attention(s);
    }
    ImGui::PushID(project_id);
    ImGui::PushID(hdr->id);
    ImGui::SetNextItemAllowOverlap();       // the hover buttons sit on top
    if (ImGui::InvisibleButton("##sess", ImVec2(w, h))) {
        subview_close();
        state_open_session(project_id, hdr->id);
    }
    drag_source(project_id, hdr->id, title);
    if (drop_here) drop_target(project_id);
    const bool hov = row_hovered(a, ImVec2(a.x + w, a.y + h));      // the row or its Pin / Archive buttons
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        str_copy(s_menu_project, sizeof(s_menu_project), project_id);
        s_menu_session = *hdr;
        str_copy(s_menu_session.title, sizeof(s_menu_session.title), title);
        s_open_sess_menu = true;
    }
    const bool tip = !ImGui::IsDragDropActive() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip);
    const bool untitled = !title[0];
    const char* label = untitled ? "Untitled" : title;
    const f32 round = st.FrameRounding;
    const f32 indent = px(fs * 2.5f);
    const ImVec2 pill(a.x + px(fs * 1.1f), a.y);
    if (active) dl->AddRectFilled(pill, ImVec2(a.x + w, a.y + h), col32(g_pal.primary_container), round);
    else if (hov) ui_hot_rect(dl, pill, ImVec2(a.x + w, a.y + h));
    if (open >= 0) sessui_draw_dot(dl, ImVec2(a.x + px(fs * 1.65f), a.y + h * 0.5f), px(fs * 0.18f), badge);
    else if (hdr->flags & SESSION_PINNED) ui_icon(dl, ImVec2(a.x + px(fs * 1.65f), a.y + h * 0.5f), ICON_PIN, px(fs * 0.8f), col32(g_pal.on_surface_variant));
    char when[32];
    sui_relative_time(now, hdr->mtime_ms ? hdr->mtime_ms : hdr->created_ms, when, sizeof(when));
    const f32 sf = px(fs * 0.86f);
    const f32 ww = text_width(g_fonts.regular, sf, when, nullptr);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    if (!hov) dl->AddText(g_fonts.regular, sf, ImVec2(a.x + w - ww - px(fs * 0.4f), a.y + px((h - sf) * 0.5f)), dim, when);
    const bool archived = (hdr->flags & SESSION_ARCHIVED) != 0;
    const ImU32 tc = attention ? col32(g_pal.primary) : untitled || archived ? dim : active ? col32(g_pal.on_primary_container) : col32(g_pal.on_surface);
    // Hovered: quick Pin / Archive buttons instead of the time.
    f32 text_right = a.x + w - ww - px(fs * 1.0f);
    bool btn_hov = false;
    if (hov) {
        const f32 bs = px(h * 0.82f), by = a.y + px((h - bs) * 0.5f);
        const bool pinned = (hdr->flags & SESSION_PINNED) != 0;
        f32 bx = a.x + w - bs - px(fs * 0.2f);
        ImGui::SetCursorScreenPos(ImVec2(bx, by));
        if (ui_icon_button("##archive", archived ? ICON_UNARCHIVE : ICON_ARCHIVE, archived ? "Unarchive" : "Archive", bs))
            queue_flags(project_id, hdr->id, title, hdr->flags,
                        archived ? (u8)(hdr->flags & ~SESSION_ARCHIVED) : (u8)((hdr->flags | SESSION_ARCHIVED) & ~SESSION_PINNED));
        btn_hov |= ImGui::IsItemHovered();
        bx -= bs;
        if (!archived) {
            ImGui::SetCursorScreenPos(ImVec2(bx, by));
            if (ui_icon_button("##pin", pinned ? ICON_UNPIN : ICON_PIN, pinned ? "Unpin" : "Pin to the top", bs))
                queue_flags(project_id, hdr->id, title, hdr->flags, (u8)(hdr->flags ^ SESSION_PINNED));
            btn_hov |= ImGui::IsItemHovered();
            bx -= bs;
        }
        text_right = bx - px(fs * 0.3f);
    }
    const bool cut = text_clip(dl, attention ? g_fonts.bold : g_fonts.regular, fs, ImVec2(a.x + indent, a.y + px((h - fs) * 0.5f)), tc, label, text_right);
    if (tip && !btn_hov) {
        if (cut && badge != BADGE_NONE) ui_tooltip("%s \xE2\x80\x94 %s", label, sessui_badge_label(badge));
        else if (cut) ui_tooltip("%s", label);
        else if (badge != BADGE_NONE) ui_tooltip("%s", sessui_badge_label(badge));
    }
    const bool subs = open >= 0 && prj_subs_toggle((u32)open, a.x, a.y, h);
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h + st.ItemSpacing.y * 0.15f));
    if (subs) prj_subs_rows((u32)open);
    ImGui::PopID();
    ImGui::PopID();
}

// A dim action row under a group header ("+ New chat", "Show 12 more"): `plus` draws a "+" in the badge column.
static bool action_row(const char* id, const char* label, bool plus) {
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const f32 indent = px(fs * 2.5f);
    const ImU32 col = col32(hov ? g_pal.on_surface : g_pal.on_surface_variant);
    if (plus) ui_icon(dl, ImVec2(a.x + px(fs * 1.65f), a.y + h * 0.5f), ICON_ADD, px(fs * 0.85f), col);
    dl->AddText(g_fonts.regular, fs, ImVec2(a.x + indent, a.y + px((h - fs) * 0.5f)), col, label);
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h + st.ItemSpacing.y * 0.15f));
    return clicked;
}

// ---- panel ---------------------------------------------------------------------------------------------

static void empty_state() {
    const f32 fs = ImGui::GetFontSize();
    const f32 w = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(0, px(fs * 0.3f)));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
    ImGui::TextUnformatted("No projects yet. A project is a folder the agent works in; its sessions are listed here.");
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, px(fs * 0.5f)));
    if (ui_button(ICON_NEW_FOLDER "  Add a project folder\xE2\x80\xA6", UI_BTN_FILLED, ImVec2(w, px(ImGui::GetFrameHeight() * 1.3f)))) prj_pick_start();
}

// Projects by last use, newest first.
static u32 sorted_projects(u32* out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < g_projects.rows.count && n < cap; ++i) {
        u32 k = n++;
        const u64 t = g_projects.rows.data[i].last_used_ms;
        while (k > 0 && g_projects.rows.data[out[k - 1]].last_used_ms < t) {
            out[k] = out[k - 1];
            --k;
        }
        out[k] = i;
    }
    return n;
}

static constexpr u32 CHATS_FOLDED_MAX = 8;     // chats shown before "Show N more"

static bool title_hit(const SessionHeader* h) { return sui_title_matches(h->title[0] ? h->title : "Untitled", s_query); }

// Pinned and archived sessions leave their group: Pinned sits on top, Archived folds at the bottom.
static bool in_group(const SessionHeader* h) { return !(h->flags & (SESSION_PINNED | SESSION_ARCHIVED)); }

namespace {
struct FlaggedRow {
    char project[PROJECT_ID_LEN];
    SessionHeader h;            // a copy: the lists may refresh while drawing
};
}  // namespace

static Vec<FlaggedRow> s_pinned, s_archived;

// Pinned (not archived) / archived sessions of the Chats group and every project, newest first, search applied.
static void collect_flagged(const u32* order, u32 n) {
    s_pinned.count = s_archived.count = 0;
    const bool searching = s_query[0] != 0;
    for (u32 k = 0; k <= n; ++k) {
        char pid[PROJECT_ID_LEN];
        str_copy(pid, sizeof(pid), k == 0 ? CHATS_ID : g_projects.rows.data[order[k - 1]].id);
        const Vec<SessionHeader>* list = prj_sessions(pid);
        for (u32 i = 0; list && i < list->count; ++i) {
            const SessionHeader* h = &list->data[i];
            if (in_group(h) || (searching && !title_hit(h))) continue;
            Vec<FlaggedRow>* dst = (h->flags & SESSION_ARCHIVED) ? &s_archived : &s_pinned;
            if (!vec_reserve(dst, dst->count + 1)) continue;
            u32 at = dst->count++;
            const u64 t = h->mtime_ms ? h->mtime_ms : h->created_ms;
            while (at > 0 && (dst->data[at - 1].h.mtime_ms ? dst->data[at - 1].h.mtime_ms : dst->data[at - 1].h.created_ms) < t) {
                dst->data[at] = dst->data[at - 1];
                --at;
            }
            str_copy(dst->data[at].project, sizeof(dst->data[at].project), pid);
            dst->data[at].h = *h;
        }
    }
}

// Fold header of the Archived section. True when clicked.
static bool archived_header(bool expanded, u32 count) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::InvisibleButton("##archived", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const ImU32 dim = col32(hov ? g_pal.on_surface : g_pal.on_surface_variant);     // no hover box: lights up
    const f32 cy = a.y + h * 0.5f;
    ui_icon(dl, ImVec2(a.x + px(fs * 0.55f), cy), expanded ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(fs * 0.62f), dim);
    ui_icon(dl, ImVec2(a.x + px(fs * 1.65f), cy), ICON_ARCHIVE, fs, dim);
    char label[48];
    snprintf(label, sizeof(label), "Archived  %u", count);
    dl->AddText(g_fonts.regular, fs, ImVec2(a.x + px(fs * 2.5f), a.y + px((h - fs) * 0.5f)), dim, label);
    return clicked;
}

// Fold header of the Pinned section, styled like a group row (group_row). True when clicked.
static bool pinned_header(bool expanded, u32 count) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight() + 2);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::InvisibleButton("##pinned", ImVec2(w, h));
    if (ImGui::IsItemHovered()) ui_hot_rect(dl, a, ImVec2(a.x + w, a.y + h));
    const ImU32 dim = col32(g_pal.on_surface_variant);
    const f32 cy = a.y + h * 0.5f;
    ui_icon(dl, ImVec2(a.x + px(fs * 0.55f), cy), expanded ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(fs * 0.62f), dim);
    ui_icon(dl, ImVec2(a.x + px(fs * 1.65f), cy), ICON_PIN, fs, col32(g_pal.primary, 0.9f));
    char n[16];
    snprintf(n, sizeof(n), "%u", count);
    const f32 right = a.x + w - px(fs * 0.4f);
    const f32 cw = text_width(g_fonts.regular, fs * 0.86f, n, nullptr);
    dl->AddText(g_fonts.bold, fs, ImVec2(a.x + px(fs * 2.5f), a.y + px((h - fs) * 0.5f)), col32(g_pal.on_surface), "Pinned");
    dl->AddText(g_fonts.regular, px(fs * 0.86f), ImVec2(right - cw, a.y + px((h - fs * 0.86f) * 0.5f)), dim, n);
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h + ImGui::GetStyle().ItemSpacing.y * 0.25f));
    return clicked;
}

// One group (the Chats group: p = null): header, then when expanded its sessions newest first. False when the
// search hides it.
static bool draw_group(const char* id, const char* name, const Project* p, u64 now) {
    const f32 fs = ImGui::GetFontSize();
    const bool chats = !p;
    const bool searching = s_query[0] != 0;
    const Vec<SessionHeader>* list = prj_sessions(id);
    u32 count = 0;
    for (u32 i = 0; list && i < list->count; ++i) count += in_group(&list->data[i]);
    const bool name_hit = searching && sui_title_matches(name, s_query);
    u32 hits = 0;
    if (searching && list)
        for (u32 i = 0; i < list->count; ++i) hits += in_group(&list->data[i]) && title_hit(&list->data[i]);
    if (searching && !hits && !name_hit) return false;
    const bool expanded = searching || is_expanded(id);
    if (group_row(id, name, p, expanded, count) && !searching) set_expanded(id, !expanded);
    if (!expanded) return true;
    u32 drawn = 0, hidden = 0;
    for (u32 i = 0; list && i < list->count; ++i) {
        const SessionHeader* h = &list->data[i];
        if (!in_group(h) || (searching && !name_hit && !title_hit(h))) continue;
        // Folded Chats list: the newest few, plus an open / active chat further down.
        if (chats && !searching && !s_chats_all && drawn >= CHATS_FOLDED_MAX && sessui_find_open(id, h->id) < 0) {
            ++hidden;
            continue;
        }
        session_row(id, h, now, true);
        ++drawn;
    }
    char more[64];
    if (hidden) {
        snprintf(more, sizeof(more), "Show %u more", hidden);
        if (action_row("##more", more, false)) toggle_fold(&s_chats_all);
    } else if (chats && s_chats_all && !searching && count > CHATS_FOLDED_MAX && action_row("##less", "Show fewer", false)) {
        toggle_fold(&s_chats_all);
    }
    if (!count && !searching && !chats) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + px(fs * 2.5f));
        ImGui::TextDisabled("No sessions yet");
    }
    ImGui::Dummy(ImVec2(0, px(fs * 0.2f)));
    return true;
}

// "Projects" section header with trailing "Clean up project worktrees" (when projects exist) and "Add folder".
static void projects_section_header(bool has_projects) {
    const f32 fs = ImGui::GetFontSize();
    const f32 sz = floorf(fs * 0.82f);
    const f32 h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(g_fonts.bold, sz, ImVec2(p.x + ImGui::GetStyle().FramePadding.x, floorf(p.y + (h - sz) * 0.5f)),
                col32(g_pal.on_surface_variant), "Projects");
    const f32 s = floorf(h * 0.9f);
    const f32 by = p.y + (h - s) * 0.5f;
    if (has_projects) {
        const bool busy = wt_clean_busy();
        ImGui::SetCursorScreenPos(ImVec2(p.x + w - s * 2.0f - px(2.0f), by));
        if (ui_icon_button("##clean_wt", ICON_CLEAN,
                           busy ? "Cleaning up project worktrees\xE2\x80\xA6"
                                : "Clean up project worktrees\nLists worktrees across all projects with no uncommitted "
                                  "changes, no unpushed commits and no activity for 24 hours, to pick which to delete.",
                           s, false, !busy))
            wt_clean_start_all();
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - s, by));
    if (ui_icon_button("Projects", ICON_NEW_FOLDER, "Add a project folder\xE2\x80\xA6", s)) prj_pick_start();
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(w, h));
}

PANEL(draw_projects, "Projects", DOCK_LEFT) {
    if (g_sessions.count != s_seen_sessions) {
        prj_sessions_invalidate(nullptr);
        s_seen_sessions = g_sessions.count;
    }
    static const AgentSession* s_last_active;
    if (s_first_frame && s_folds_loaded) s_last_active = state_active_session();      // saved folds win at startup
    if (state_active_session() != s_last_active) {      // reveal the project of a newly active session
        s_last_active = state_active_session();
        if (s_last_active) set_expanded(g_sessions.open[g_sessions.active].project, true);
    }
    const f32 fs = ImGui::GetFontSize();
    ImGui::Dummy(ImVec2(0, px(fs * 0.2f)));
    if (ui_nav_row("##new_chat_top", ICON_ADD, "New chat", "Ctrl+N") && !state_new_chat()) sessui_flash("Couldn't create the chat.", true);
    ImGui::Dummy(ImVec2(0, px(fs * 0.15f)));
    // Search: a filled field with a leading icon; hint, text and caret all start after it.
    const ImVec2 pad = ImGui::GetStyle().FramePadding;
    const f32 icon_w = px(fs * 1.6f);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad.x + icon_w, pad.y));
    ImGui::InputTextWithHint("##search", "Search sessions", s_query, sizeof(s_query));
    ImGui::PopStyleVar();
    const ImVec2 smin = ImGui::GetItemRectMin(), smax = ImGui::GetItemRectMax();
    ui_icon(ImGui::GetWindowDrawList(), ImVec2(smin.x + pad.x + fs * 0.5f, (smin.y + smax.y) * 0.5f), ICON_SEARCH, fs,
            ImGui::GetColorU32(ImGuiCol_TextDisabled));
    ImGui::Dummy(ImVec2(0, px(fs * 0.35f)));
    u32 order[256];
    const u32 n = sorted_projects(order, 256);
    if (s_first_frame && !s_folds_loaded) {     // first run: Chats and the last used project open
        set_expanded(CHATS_ID, true);
        if (n) set_expanded(g_projects.rows.data[order[0]].id, true);
    }
    s_first_frame = false;
    const u64 now = tr_now_ms();
    const bool searching = s_query[0] != 0;
    s_drop_tip[0] = 0;
    ImGui::BeginChild("##projects", ImVec2(0, 0), ImGuiChildFlags_None);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
    collect_flagged(order, n);
    u32 shown = s_pinned.count + (s_archived.count && searching ? s_archived.count : 0);
    if (s_pinned.count) {
        const bool open = searching || s_pinned_open;
        if (pinned_header(open, s_pinned.count) && !searching) toggle_fold(&s_pinned_open);
        for (u32 i = 0; open && i < s_pinned.count; ++i) session_row(s_pinned.data[i].project, &s_pinned.data[i].h, now, false);
        ImGui::Dummy(ImVec2(0, px(fs * 0.3f)));
    }
    shown += draw_group(CHATS_ID, CHATS_NAME, nullptr, now) ? 1 : 0;
    if (!searching) {           // pinned Chats group, then the projects under their section header
        ImGui::Dummy(ImVec2(0, px(fs * 0.3f)));
        projects_section_header(n > 0);
    }
    for (u32 k = 0; k < n; ++k) {
        const Project* p = &g_projects.rows.data[order[k]];
        char pid[PROJECT_ID_LEN];
        str_copy(pid, sizeof(pid), p->id);
        shown += draw_group(pid, p->name[0] ? p->name : pid, p, now) ? 1 : 0;
    }
    if (s_archived.count) {
        ImGui::Dummy(ImVec2(0, px(fs * 0.4f)));
        const bool open = searching || s_archived_open;
        if (archived_header(open, s_archived.count) && !searching) toggle_fold(&s_archived_open);
        for (u32 i = 0; open && i < s_archived.count; ++i) session_row(s_archived.data[i].project, &s_archived.data[i].h, now, false);
    }
    ImGui::PopStyleVar();
    if (!n && !searching) empty_state();
    if (searching && !shown) ImGui::TextDisabled("No sessions match \xE2\x80\x9C%s\xE2\x80\x9D", s_query);
    if (s_open_prj_menu) ImGui::OpenPopup("##prj_menu");
    if (s_open_sess_menu) ImGui::OpenPopup("##sess_menu");
    s_open_prj_menu = s_open_sess_menu = false;
    if (ImGui::BeginPopup("##prj_menu")) {
        prj_project_menu(s_menu_project);
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##sess_menu")) {
        prj_session_menu(s_menu_project, &s_menu_session);
        ImGui::EndPopup();
    }
    ImGui::EndChild();
    if (s_drop_tip[0]) ui_tooltip("%s", s_drop_tip);
    prj_dialogs_draw();
    archive_tasks_dialog();
    apply_flags();
    apply_move();
}
