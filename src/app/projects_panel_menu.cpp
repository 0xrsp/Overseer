// Projects panel context menus + dialogs (app/projects_panel.h): session Rename / Delete / Close, project
// Settings / New session / Open folder / Remove from list, the Chats group's New chat / Open folder, and File >
// New chat (Ctrl+N) / Add a project folder. Deleting a session also deletes its checkpoints (a chat: optionally its
// scratch folder); removing a project only drops it from the list (files untouched).
#include "app/ade_mcp.h"
#include "app/chat_view.h"
#include "app/md_flow.h"
#include "app/palette.h"
#include "app/panel.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "app/worktree_clean_ui.h"
#include "zc/str.h"
#include "project/paths.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

namespace {
enum DialogKind : u8 { DLG_NONE, DLG_RENAME, DLG_DELETE, DLG_REMOVE_PROJECT };
struct Dialog {
    u8 kind;
    bool open_now;          // OpenPopup on the next draw
    char project[PROJECT_ID_LEN];
    char session[SESSION_ID_CAP];
    char title[256];        // current title / project name (labels)
    char edit[256];         // rename input
    bool chat;              // a project-less chat (DLG_DELETE offers its scratch folder)
    bool delete_scratch;    // also delete <data dir>\chats\<session> (default on)
    char scratch[1024];     // that folder, "" when it doesn't exist
};
}  // namespace

static Dialog s_dlg;

static void ask(u8 kind, const char* project, const char* session, const char* title) {
    s_dlg = {};
    s_dlg.kind = kind;
    s_dlg.open_now = true;
    str_copy(s_dlg.project, sizeof(s_dlg.project), project);
    str_copy(s_dlg.session, sizeof(s_dlg.session), session ? session : "");
    str_copy(s_dlg.title, sizeof(s_dlg.title), title && title[0] ? title : "Untitled");
    str_copy(s_dlg.edit, sizeof(s_dlg.edit), title ? title : "");
    s_dlg.chat = chats_is(project);
    s_dlg.delete_scratch = true;
    if (s_dlg.chat && session && (!chats_scratch_dir(session, false, s_dlg.scratch, sizeof(s_dlg.scratch)) || !path_is_dir(s_dlg.scratch)))
        s_dlg.scratch[0] = 0;
}

// ---- menus ---------------------------------------------------------------------------------------------

void prj_session_menu(const char* project_id, const SessionHeader* h) {
    const i32 open = sessui_find_open(project_id, h->id);
    if (ImGui::MenuItem("Open")) state_open_session(project_id, h->id);
    if (ImGui::MenuItem("Rename\xE2\x80\xA6")) ask(DLG_RENAME, project_id, h->id, h->title);
    if (ImGui::MenuItem("Close", nullptr, false, open >= 0 && !g_sessions.open[open].background)) state_close_tab(open);
    ImGui::Separator();
    const bool pinned = h->flags & SESSION_PINNED, archived = h->flags & SESSION_ARCHIVED;
    if (!archived && ImGui::MenuItem(pinned ? "Unpin" : "Pin to the top")) prj_set_session_flags(project_id, h, (u8)(h->flags ^ SESSION_PINNED));
    if (ImGui::MenuItem(archived ? "Unarchive" : "Archive"))
        prj_set_session_flags(project_id, h, archived ? (u8)(h->flags & ~SESSION_ARCHIVED) : (u8)((h->flags | SESSION_ARCHIVED) & ~SESSION_PINNED));
    if (ImGui::BeginMenu("Move to", g_projects.rows.count > 0 || !chats_is(project_id))) {
        if (!chats_is(project_id) && ImGui::MenuItem(CHATS_NAME)) prj_move_session(project_id, h->id, h->title, CHATS_ID);
        for (u32 i = 0; i < g_projects.rows.count; ++i) {
            const Project* p = &g_projects.rows.data[i];
            if (strcmp(p->id, project_id) && ImGui::MenuItem(p->name[0] ? p->name : p->id)) prj_move_session(project_id, h->id, h->title, p->id);
        }
        ImGui::EndMenu();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Delete\xE2\x80\xA6")) ask(DLG_DELETE, project_id, h->id, h->title);
}

void prj_project_menu(const char* project_id) {
    if (chats_is(project_id)) {
        if (ImGui::MenuItem("New chat", "Ctrl+N") && !state_new_chat()) sessui_flash("Couldn't create the chat.", true);
        char dir[1024];
        const bool any = paths_chats_dir(dir, sizeof(dir)) && path_is_dir(dir);
        if (ImGui::MenuItem("Open scratch folders in Explorer", nullptr, false, any)) ui_open_folder(dir);
        return;
    }
    Project* p = projects_find(&g_projects, project_id);
    if (!p) return;
    if (ImGui::MenuItem("New session") && !state_new_session(project_id)) sessui_flash("Couldn't create the session.", true);
    if (ImGui::MenuItem("Settings\xE2\x80\xA6")) project_settings_open(project_id);
    if (ImGui::MenuItem("Open folder in Explorer", nullptr, false, p->root_count > 0)) ui_open_folder(p->roots[0]);
    if (ImGui::MenuItem("Clean up worktrees\xE2\x80\xA6", nullptr, false, p->root_count > 0 && !wt_clean_busy()))
        wt_clean_start_project(project_id);
    ImGui::Separator();
    if (ImGui::MenuItem("Remove from list\xE2\x80\xA6")) ask(DLG_REMOVE_PROJECT, project_id, nullptr, p->name);
}

// ---- actions -------------------------------------------------------------------------------------------

static void rename_session() {
    const i32 open = sessui_find_open(s_dlg.project, s_dlg.session);
    if (open >= 0) sess_set_title(g_sessions.open[open].s, s_dlg.edit);
    else if (!session_set_title(s_dlg.project, s_dlg.session, s_dlg.edit)) sessui_flash("Couldn't rename the session.", true);
    prj_sessions_invalidate(s_dlg.project);
}

// Deletes a folder tree (checkpoint blobs + index). Bounded depth; never follows reparse points.
static void delete_tree(const wchar_t* dir, u32 depth) {
    if (depth > 8) return;
    wchar_t pat[1100];
    if (swprintf(pat, 1100, L"%s\\*", dir) < 0) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t child[1100];
            if (swprintf(child, 1100, L"%s\\%s", dir, fd.cFileName) < 0) continue;
            const bool sub = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
            if (sub) delete_tree(child, depth + 1);
            else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(child);
            else DeleteFileW(child);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

bool prj_delete_session(const char* project_id, const char* session_id, bool delete_scratch, bool* scratch_failed) {
    *scratch_failed = false;
    char project[PROJECT_ID_LEN], session[SESSION_ID_CAP];      // the caller's strings may live in what closes below
    str_copy(project, sizeof(project), project_id);
    str_copy(session, sizeof(session), session_id);
    const i32 open = sessui_find_open(project, session);
    const bool dropped = open >= 0 && state_close_session(open);     // a blank session's file is already gone
    const bool ok = dropped || session_delete(project, session);
    chat_draft_drop(project, session);
    char dir[1024];
    wchar_t w[1024];
    if (paths_checkpoints_dir(session, dir, sizeof(dir)) && wide_from_utf8_trunc(w, 1024, dir)) {
        const DWORD a = GetFileAttributesW(w);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT)) RemoveDirectoryW(w);     // a link: never its target's files
        else delete_tree(w, 0);
    }
    // Only ever <data dir>\chats\<session id>: chats_scratch_delete rebuilds and checks that path itself.
    if (chats_is(project) && delete_scratch && chats_scratch_dir(session, false, dir, sizeof(dir)) && path_is_dir(dir))
        *scratch_failed = !chats_scratch_delete(session);
    ade_spawn_deleted(project, session);
    prj_sessions_invalidate(project);
    return ok;
}

static void delete_session() {
    bool scratch_failed;
    if (!prj_delete_session(s_dlg.project, s_dlg.session, s_dlg.chat && s_dlg.delete_scratch && s_dlg.scratch[0], &scratch_failed))
        sessui_flash("Couldn't delete the session file.", true);
    else if (scratch_failed)
        sessui_flash("Some files in the chat's scratch folder couldn't be deleted (in use?).", true);
}

void prj_remove_project(const char* project_id) {
    char id[PROJECT_ID_LEN];
    str_copy(id, sizeof(id), project_id);       // the caller's string may live in what closes below
    for (i32 i = (i32)g_sessions.count - 1; i >= 0; --i)
        if (!strcmp(g_sessions.open[i].project, id)) state_close_session(i);
    projects_remove(&g_projects, id);
    state_projects_changed();
    prj_sessions_invalidate(id);
}

// ---- dialogs -------------------------------------------------------------------------------------------

static bool buttons(const char* ok, bool danger, bool ok_enabled = true) {
    bool r = false;
    ImGui::Spacing();
    ImGui::BeginDisabled(!ok_enabled);
    if (ui_button(ok, danger ? UI_BTN_DANGER : UI_BTN_FILLED) || (ok_enabled && ImGui::IsKeyPressed(ImGuiKey_Enter) && !ImGui::GetIO().WantTextInput)) r = true;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    if (r) ImGui::CloseCurrentPopup();
    return r;
}

void prj_dialogs_draw() {
    static const char* const IDS[] = { "", "Rename session", "Delete session?", "Remove project from the list?" };
    if (s_dlg.kind == DLG_NONE) return;
    const char* id = IDS[s_dlg.kind];
    if (s_dlg.open_now) {
        ImGui::OpenPopup(id);
        s_dlg.open_now = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (!ImGui::IsPopupOpen(id)) s_dlg.kind = DLG_NONE;
        return;
    }
    const f32 wrap = px(ImGui::GetFontSize() * 30);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    switch (s_dlg.kind) {
        case DLG_RENAME: {
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(wrap);
            const bool enter = ImGui::InputText("##title", s_dlg.edit, sizeof(s_dlg.edit), ImGuiInputTextFlags_EnterReturnsTrue);
            if (buttons("Rename", false) || enter) {
                rename_session();
                ImGui::CloseCurrentPopup();
            }
            break;
        }
        case DLG_DELETE:
            if (!s_dlg.chat) {
                ImGui::Text("\xE2\x80\x9C%s\xE2\x80\x9D is deleted with its transcript and checkpoints. Files in the project aren't changed.", s_dlg.title);
            } else {
                ImGui::Text("\xE2\x80\x9C%s\xE2\x80\x9D is deleted with its transcript and checkpoints.", s_dlg.title);
                if (s_dlg.scratch[0]) {
                    ImGui::Spacing();
                    ImGui::Checkbox("Also delete the chat's scratch folder", &s_dlg.delete_scratch);
                    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
                    ImGui::Indent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
                    ImGui::TextUnformatted(s_dlg.scratch);
                    ImGui::Unindent(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
                    ImGui::PopStyleColor();
                }
            }
            if (buttons("Delete", true)) delete_session();
            break;
        case DLG_REMOVE_PROJECT:
            ImGui::Text("\xE2\x80\x9C%s\xE2\x80\x9D is removed from the list and its open sessions are closed. The folder, its files and the saved "
                        "sessions stay on disk; adding the folder again brings them back.", s_dlg.title);
            if (buttons("Remove", true)) prj_remove_project(s_dlg.project);
            break;
        default: break;
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
}

// ---- File menu + Ctrl+N ------------------------------------------------------------------------------

static void new_chat() {
    if (!state_new_chat()) sessui_flash("Couldn't create the chat.", true);
}

static bool can_clean_worktrees() { return g_projects.rows.count > 0 && !wt_clean_busy(); }

COMMAND(cmd_new_chat, "File", "New chat", "Ctrl+N", "conversation session start") { new_chat(); }
COMMAND(cmd_add_project, "File", "Add a project folder\xE2\x80\xA6", nullptr, "open folder repository workspace") { prj_pick_start(); }
COMMAND_IF(cmd_clean_worktrees, "File", "Clean up project worktrees\xE2\x80\xA6", nullptr, "git branches remove stale delete",
           can_clean_worktrees) { wt_clean_start_all(); }

APP_HOOK(prj_file_menu, HOOK_MENU) {
    if (!ImGui::BeginMenu("File")) return;      // appends to main_gui's File menu
    MENU_COMMAND(cmd_new_chat);
    MENU_COMMAND(cmd_add_project);
    MENU_COMMAND(cmd_clean_worktrees);
    ImGui::EndMenu();
}

APP_HOOK(prj_new_chat_key, HOOK_FRAME) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_N, false)) new_chat();
}
