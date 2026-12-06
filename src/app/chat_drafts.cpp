// Composer drafts per session (app/chat_view.h): the text and attachments typed into one session's composer stay
// with it while another session is shown, and come back when it is shown again. In memory for this run of the app.
//
// The composer holds the shown session's draft (s_current); the table holds everyone else's. A switch moves the
// composer's content into the table under the old key and the new key's draft (if any) out of it.
#include "agent/attach.h"
#include "app/chat_internal.h"
#include "app/panel.h"
#include "zc/json.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 KEY_CAP = 64;

struct Draft {
    char key[KEY_CAP];              // "<project>/<session id>"
    Vec<char> text;                 // NUL-terminated
    AttachFile atts[CHAT_ATT_MAX];
    u32 att_count;
};
}  // namespace

static Vec<Draft*> s_drafts;
static char s_current[KEY_CAP];     // key whose draft is in the composer ("" = no session)

static void make_key(const char* project, const char* id, char* out) {
    if (project && project[0] && id && id[0]) snprintf(out, KEY_CAP, "%s/%s", project, id);
    else out[0] = 0;
}

static i32 find(const char* key) {
    for (u32 i = 0; i < s_drafts.count; ++i)
        if (!strcmp(s_drafts.data[i]->key, key)) return (i32)i;
    return -1;
}

static bool text_blank(const Vec<char>* v) {
    for (u32 i = 0; i < v->count && v->data[i]; ++i)
        if (v->data[i] != ' ' && v->data[i] != '\n' && v->data[i] != '\r' && v->data[i] != '\t') return false;
    return true;
}

static void remove_at(u32 i) {
    Draft* d = s_drafts.data[i];
    for (u32 k = 0; k < d->att_count; ++k) attach_free(&d->atts[k]);
    vec_free(&d->text);
    free(d);
    s_drafts.data[i] = s_drafts.data[--s_drafts.count];
}

// Moves the composer's content into a draft for `key` (none when the composer is empty).
static void stash(const char* key) {
    if (chat_input_blank() && !chat_att_count()) {
        chat_input_clear();
        return;
    }
    Draft* d = (Draft*)calloc(1, sizeof(Draft));
    if (!d || !vec_push(&s_drafts, d)) {
        free(d);
        return;         // out of memory: the content stays in the composer
    }
    str_copy(d->key, sizeof(d->key), key);
    chat_input_swap(&d->text);
    chat_att_swap(d->atts, &d->att_count);
}

void chat_draft_switch(const char* project, const char* id) {
    char key[KEY_CAP];
    make_key(project, id, key);
    if (!strcmp(key, s_current)) return;
    // Content shown with no session (dev ADE_DEMO_DRAFT / ADE_DEMO_ATTACH at start) goes along to the first one.
    if (s_current[0]) {
        const i32 old = find(s_current);    // a leftover entry for the shown key (shouldn't happen): replaced
        if (old >= 0) remove_at((u32)old);
        stash(s_current);
    }
    const i32 i = find(key);
    if (i >= 0 && chat_input_blank() && !chat_att_count()) {
        Draft* d = s_drafts.data[i];
        chat_input_swap(&d->text);
        chat_att_swap(d->atts, &d->att_count);
        remove_at((u32)i);
    }
    str_copy(s_current, sizeof(s_current), key);
}

bool chat_draft_has(const char* project, const char* id) {
    char key[KEY_CAP];
    make_key(project, id, key);
    if (!key[0]) return false;
    if (!strcmp(key, s_current)) return !chat_input_blank() || chat_att_count();
    const i32 i = find(key);
    return i >= 0 && (!text_blank(&s_drafts.data[i]->text) || s_drafts.data[i]->att_count);
}

// Dev: ADE_DEMO_DRAFT=<text> starts with this in the composer (GUI checks of drafts).
APP_HOOK(chat_drafts_init, HOOK_INIT) {
    char text[2048];
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_DRAFT", text, sizeof(text));
    if (n && n < sizeof(text)) chat_set_input(text);
}

APP_HOOK(chat_drafts_shutdown, HOOK_SHUTDOWN) {
    while (s_drafts.count) remove_at(s_drafts.count - 1);
    vec_free(&s_drafts);
}

void chat_draft_drop(const char* project, const char* id) {
    char key[KEY_CAP];
    make_key(project, id, key);
    if (!key[0]) return;
    if (!strcmp(key, s_current)) {
        chat_input_clear();
        for (u32 n = chat_att_count(); n-- > 0;) chat_att_remove(n);
    }
    const i32 i = find(key);
    if (i >= 0) remove_at((u32)i);
}

void chat_draft_move(const char* project, const char* id, const char* to_project) {
    char key[KEY_CAP], moved[KEY_CAP];
    make_key(project, id, key);
    make_key(to_project, id, moved);
    if (!key[0] || !moved[0]) return;
    if (!strcmp(key, s_current)) str_copy(s_current, sizeof(s_current), moved);
    const i32 i = find(key);
    if (i >= 0) str_copy(s_drafts.data[i]->key, KEY_CAP, moved);
}

void chat_draft_restore(const char* project, const char* id, const char* text, AttachFile* atts, u32 att_count) {
    char key[KEY_CAP];
    make_key(project, id, key);
    if (key[0] && !strcmp(key, s_current)) {
        if (text && text[0]) chat_set_input(text);
        if (att_count) chat_att_restore(atts, att_count);
        else if (!text || !text[0]) chat_composer_focus();
        return;
    }
    if (!key[0]) {
        for (u32 k = 0; k < att_count; ++k) {
            attach_free(&atts[k]);
            atts[k] = {};
        }
        return;
    }
    const i32 existing = find(key);
    Draft* d = existing >= 0 ? s_drafts.data[existing] : (Draft*)calloc(1, sizeof(Draft));
    if (!d || (existing < 0 && !vec_push(&s_drafts, d))) {
        if (existing < 0) free(d);
        for (u32 k = 0; k < att_count; ++k) {
            attach_free(&atts[k]);
            atts[k] = {};
        }
        return;
    }
    if (existing < 0) str_copy(d->key, sizeof(d->key), key);
    if (text && text[0]) {
        d->text.count = 0;
        buf_append(&d->text, text, (u32)strlen(text));
        buf_append(&d->text, "", 1);
    }
    for (u32 k = 0; k < att_count; ++k) {
        if (d->att_count < CHAT_ATT_MAX) d->atts[d->att_count++] = atts[k];
        else attach_free(&atts[k]);
        atts[k] = {};
    }
}
