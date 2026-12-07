// Command palette rows for the app's data (app/palette.h): saved chats of every project (newest first), projects
// (new session, settings, folder) and accounts.
#include "app/accounts_ui.h"
#include "app/icons.h"
#include "app/palette.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "project/chats.h"
#include "zc/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- chats ---------------------------------------------------------------------------------------------------

static void run_chat(const PaletteItem* it) {
    subview_close();
    if (!state_open_session(it->a, it->b)) sessui_flash("Couldn't open the chat.", true);
}

static int cmp_newest(const void* a, const void* b) {
    const SessionHeader* x = *(const SessionHeader* const*)a;
    const SessionHeader* y = *(const SessionHeader* const*)b;
    return x->mtime_ms > y->mtime_ms ? -1 : x->mtime_ms < y->mtime_ms ? 1 : 0;
}

static void add_project_chats(Vec<const SessionHeader*>* all, const char* project_id) {
    const Vec<SessionHeader>* list = prj_sessions(project_id);
    if (!list) return;
    for (u32 i = 0; i < list->count; ++i) {
        const SessionHeader* h = &list->data[i];
        if (!vec_push(all, h)) return;
    }
}

PALETTE_SOURCE(chats_palette) {
    Vec<const SessionHeader*> all = {};
    add_project_chats(&all, CHATS_ID);
    for (u32 i = 0; i < g_projects.rows.count; ++i) add_project_chats(&all, g_projects.rows.data[i].id);
    qsort(all.data, all.count, sizeof(all.data[0]), cmp_newest);
    for (u32 i = 0; i < all.count; ++i) {
        const SessionHeader* h = all.data[i];
        PaletteItem* it = palette_add(out, PAL_CHAT, h->title[0] ? h->title : "Untitled", run_chat);
        if (!it) break;
        const bool archived = (h->flags & SESSION_ARCHIVED) != 0;
        snprintf(it->detail, sizeof(it->detail), archived ? "%s \xC2\xB7 archived" : "%s", state_project_name(h->project));
        str_copy(it->a, sizeof(it->a), h->project);
        str_copy(it->b, sizeof(it->b), h->id);
        it->icon = archived ? ICON_ARCHIVE : (h->flags & SESSION_PINNED) ? ICON_PIN : ICON_CHAT;
        it->keywords = "chat session conversation";
    }
    vec_free(&all);
}

// ---- projects ------------------------------------------------------------------------------------------------

static void run_new_session(const PaletteItem* it) {
    subview_close();
    if (!state_new_session(it->a)) sessui_flash("Couldn't create the session.", true);
}

static void run_project_settings(const PaletteItem* it) { project_settings_open(it->a); }

static void run_project_folder(const PaletteItem* it) {
    for (u32 i = 0; i < g_projects.rows.count; ++i) {
        const Project* p = &g_projects.rows.data[i];
        if (!strcmp(p->id, it->a) && p->root_count) ui_open_folder(p->roots[0]);
    }
}

static void add_project_row(PaletteSink* out, const Project* p, const char* fmt, PaletteRun run, const char* icon, const char* keywords) {
    char label[192];
    snprintf(label, sizeof(label), fmt, p->name[0] ? p->name : p->id);
    PaletteItem* it = palette_add(out, PAL_PROJECT, label, run);
    if (!it) return;
    str_copy(it->detail, sizeof(it->detail), p->root_count ? p->roots[0] : "Project");
    str_copy(it->a, sizeof(it->a), p->id);
    it->icon = icon;
    it->keywords = keywords;
}

PALETTE_SOURCE(projects_palette) {
    for (u32 i = 0; i < g_projects.rows.count; ++i) {
        const Project* p = &g_projects.rows.data[i];
        add_project_row(out, p, "New session in %s", run_new_session, ICON_ADD, "project chat start");
        add_project_row(out, p, "Project settings: %s", run_project_settings, ICON_SETTINGS, "project defaults instructions");
        if (p->root_count) add_project_row(out, p, "Open folder: %s", run_project_folder, ICON_FOLDER_OPEN, "project explorer");
    }
}

// ---- accounts ------------------------------------------------------------------------------------------------

static void run_account(const PaletteItem* it) { accounts_ui_open_at(it->n); }

PALETTE_SOURCE(accounts_palette) {
    for (u32 i = 0; i < g_accounts.rows.count; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        char label[96];
        snprintf(label, sizeof(label), "Account: %s", a->label);
        PaletteItem* it = palette_add(out, PAL_ACCOUNT, label, run_account);
        if (!it) return;
        str_copy(it->detail, sizeof(it->detail), ui_account_kind_name(a->kind, a->harness));
        it->n = a->id;
        it->keywords = "accounts api key login";
    }
}
