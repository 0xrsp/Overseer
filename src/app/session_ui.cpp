// Session UI glue (app/session_ui.h): demo flags, badges, the queued-action runner.
#include "app/session_ui.h"
#include "agent/attach.h"
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/chat_view.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "app/theme.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

bool demo_env(const char* name) {
    char v[16];
    const DWORD n = GetEnvironmentVariableA(name, v, sizeof(v));
    return n > 0 && n < sizeof(v) && strcmp(v, "0") != 0;
}

bool demo_chat() {
    static i8 s_on = -1;
    if (s_on < 0) {
        static const char* const VARS[] = { "ADE_DEMO_CHAT", "ADE_DEMO_PERMISSION", "ADE_DEMO_QUESTION", "ADE_DEMO_TODOS",
                                            "ADE_DEMO_STATUS", "ADE_DEMO_MESSAGES", "ADE_DEMO_QUEUE", "ADE_DEMO_PR" };
        s_on = 0;
        for (const char* v : VARS) s_on |= demo_env(v) ? 1 : 0;
    }
    return s_on == 1;
}

// ---- badges --------------------------------------------------------------------------------------------

u8 sessui_badge_of(u8 state) {
    switch (state) {
        case SS_STREAMING:
        case SS_TOOLS:
        case SS_RETRY_WAIT: return BADGE_RUNNING;
        case SS_PERMISSION:
        case SS_QUESTION: return BADGE_WAITING;
        case SS_ERROR: return BADGE_ERROR;
        default: return BADGE_NONE;
    }
}

u8 sessui_badge(AgentSession* s) {
    if (!s) return BADGE_NONE;
    sess_lock_read(s);
    const SessStatus* st = sess_status(s);
    const u8 b = st ? sessui_badge_of(st->state) : BADGE_NONE;
    sess_unlock_read(s);
    return b;
}

ImVec4 sessui_badge_color(u8 badge) {
    switch (badge) {
        case BADGE_RUNNING: return g_pal.primary;
        case BADGE_WAITING: return g_pal.warn;
        case BADGE_ERROR: return g_pal.error;
        default: return g_pal.on_surface_variant;
    }
}

const char* sessui_badge_label(u8 badge) {
    switch (badge) {
        case BADGE_RUNNING: return "running";
        case BADGE_WAITING: return "waiting for you";
        case BADGE_ERROR: return "error";
        default: return "";
    }
}

void sessui_draw_dot(ImDrawList* dl, ImVec2 c, f32 r, u8 badge) {
    if (badge == BADGE_NONE) {
        dl->AddCircle(c, r * 0.9f, col32(g_pal.on_surface_variant, 0.6f), 12, 1.0f);
        return;
    }
    f32 a = 1.0f;
    if (badge == BADGE_RUNNING) {
        a = 0.45f + 0.55f * (0.5f + 0.5f * (f32)sin(ImGui::GetTime() * 4.0));
        app_wake_in(1.0 / 20.0);
    }
    dl->AddCircleFilled(c, r, col32(sessui_badge_color(badge), a), 12);
}

i32 sessui_find_open(const char* project_id, const char* session_id) {
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (!strcmp(g_sessions.open[i].project, project_id) && !strcmp(g_sessions.open[i].id, session_id)) return (i32)i;
    return -1;
}

// ---- flash message -------------------------------------------------------------------------------------

static char s_flash[512];
static bool s_flash_error;
static f64 s_flash_until;

void sessui_flash(const char* text, bool error) {
    str_copy(s_flash, sizeof(s_flash), text);
    s_flash_error = error;
    s_flash_until = timer_now() + (error ? 10.0 : 5.0);
    app_wake_in(error ? 10.05 : 5.05);
}

const char* sessui_flash_text(bool* error) {
    if (!s_flash[0] || timer_now() > s_flash_until) return nullptr;
    *error = s_flash_error;
    return s_flash;
}

// ---- queued actions ------------------------------------------------------------------------------------

namespace {
enum SessOpKind : u8 { OP_SEND, OP_STOP, OP_UNQUEUE, OP_SEND_NOW, OP_SETTINGS, OP_PERMISSION, OP_QUESTION, OP_REWIND, OP_UNSEND, OP_RETRY, OP_COMPACT, OP_CLEAR, OP_WATCH, OP_REVIEW };
struct SessOp {
    u8 kind;
    u8 answer;
    AgentSession* s;
    u32 keep;               // OP_REWIND: messages kept; OP_UNQUEUE / OP_SEND_NOW: the queued item's id
    SessionSettings st;
    char* text;             // malloc'ed or null
    AttachFile* atts;       // OP_SEND: malloc'ed array, owned
    u32 att_count;
};
}  // namespace

static SessOp s_ops[16];
static u32 s_op_count;

static SessOp* push_op(u8 kind, AgentSession* s, const char* text) {
    if (!s || s_op_count == ARRAY_COUNT(s_ops)) return nullptr;
    SessOp* op = &s_ops[s_op_count++];
    *op = {};
    op->kind = kind;
    op->s = s;
    if (text) {
        const size_t n = strlen(text);
        op->text = (char*)malloc(n + 1);
        if (op->text) memcpy(op->text, text, n + 1);
    }
    return op;
}

bool sessui_queue_send(AgentSession* s, const char* text, AttachFile* atts, u32 att_count) {
    SessOp* op = push_op(OP_SEND, s, text);
    if (!op) return false;
    if (!att_count) return true;
    op->atts = (AttachFile*)malloc(sizeof(AttachFile) * att_count);
    if (!op->atts) {                // out of memory: nothing queued
        free(op->text);
        --s_op_count;
        return false;
    }
    memcpy(op->atts, atts, sizeof(AttachFile) * att_count);
    op->att_count = att_count;
    return true;
}
void sessui_queue_stop(AgentSession* s) { push_op(OP_STOP, s, nullptr); }
void sessui_queue_unqueue(AgentSession* s, u32 queued_id) {
    if (SessOp* op = push_op(OP_UNQUEUE, s, nullptr)) op->keep = queued_id;
}
void sessui_queue_send_now(AgentSession* s, u32 queued_id) {
    if (SessOp* op = push_op(OP_SEND_NOW, s, nullptr)) op->keep = queued_id;
}
void sessui_queue_settings(AgentSession* s, const SessionSettings* st) {
    if (SessOp* op = push_op(OP_SETTINGS, s, nullptr)) op->st = *st;
}
void sessui_queue_permission(AgentSession* s, u8 answer, const char* deny_message) {
    if (SessOp* op = push_op(OP_PERMISSION, s, deny_message)) op->answer = answer;
}
void sessui_queue_question(AgentSession* s, const char* answer) { push_op(OP_QUESTION, s, answer ? answer : ""); }
void sessui_queue_rewind(AgentSession* s, u32 keep, const char* restore_text) {
    if (SessOp* op = push_op(OP_REWIND, s, restore_text)) op->keep = keep;
}
void sessui_queue_unsend(AgentSession* s, u32 keep) {
    if (SessOp* op = push_op(OP_UNSEND, s, nullptr)) op->keep = keep;
}
void sessui_queue_retry(AgentSession* s) { push_op(OP_RETRY, s, nullptr); }
void sessui_queue_compact(AgentSession* s, const char* focus) { push_op(OP_COMPACT, s, focus ? focus : ""); }
void sessui_queue_watch(AgentSession* s, const char* target) { push_op(OP_WATCH, s, target ? target : ""); }
void sessui_queue_review(AgentSession* s, const char* arg) { push_op(OP_REVIEW, s, arg ? arg : ""); }
void sessui_queue_clear(AgentSession* s) { push_op(OP_CLEAR, s, nullptr); }

static bool still_open(AgentSession* s) {
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (g_sessions.open[i].s == s) return true;
    return false;
}

static const OpenSession* open_of(AgentSession* s) {
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (g_sessions.open[i].s == s) return &g_sessions.open[i];
    return nullptr;
}

static const char* project_of(AgentSession* s) {
    const OpenSession* o = open_of(s);
    return o ? o->project : nullptr;
}

// TurnContext for an action on s (not read-locked); flashes `what` + the reason when there is none.
static bool turn_ctx(AgentSession* s, TurnContext* ctx, const char* what) {
    sess_lock_read(s);
    const SessionSettings st = sess_settings(s);
    sess_unlock_read(s);
    const OpenSession* o = open_of(s);
    if (o && state_turn_context(o->project, o->id, st.account, ctx)) return true;
    char msg[200];
    if (o && chats_is(o->project) && acct_find((const AcctTable*)&g_accounts, st.account))
        snprintf(msg, sizeof(msg), "%s: couldn't create the chat's working folder.", what);
    else
        snprintf(msg, sizeof(msg), "%s: pick an account for this session (and check the project folder exists).", what);
    sessui_flash(msg, true);
    return false;
}

static void run_send(AgentSession* s, const char* text, const AttachFile* atts, u32 att_count) {
    TurnContext ctx;
    if (!turn_ctx(s, &ctx, "Can't send")) return;
    Attachment views[32];
    if (att_count > ARRAY_COUNT(views)) att_count = ARRAY_COUNT(views);
    for (u32 i = 0; i < att_count; ++i) views[i] = attach_view(&atts[i]);
    if (!sess_send(s, text, views, att_count, &ctx)) sessui_flash("Can't send: the account has no key or sign-in. Check it in Accounts.", true);
}

static void run_retry(AgentSession* s) {
    TurnContext ctx;
    if (!turn_ctx(s, &ctx, "Can't retry")) return;
    if (!sess_retry(s, &ctx)) sessui_flash("Nothing to retry: only a turn that ended with an error can run again.", true);
}

static void run_compact(AgentSession* s, const char* focus) {
    TurnContext ctx;
    if (!turn_ctx(s, &ctx, "Can't compact")) return;
    if (!sess_compact(s, focus, &ctx)) sessui_flash("Nothing to compact yet (or the account can't be used).", true);
}

static void run_watch(AgentSession* s, const char* target) {
    PrRef ref;
    if (!prwatch_parse_target(target, &ref)) return;    // checked when the command was typed
    TurnContext ctx;
    if (!turn_ctx(s, &ctx, "Can't watch")) return;
    char msg[400];
    if (!sess_pr_watch(s, &ref, &ctx)) {
        snprintf(msg, sizeof(msg), "Not watching #%u: it is watched already, or %u pull requests are.", ref.number, PRWATCH_MAX);
        sessui_flash(msg, true);
        return;
    }
    if (ref.owner[0]) snprintf(msg, sizeof(msg), "Watching %s/%s#%u: the agent hears when its CI finishes.", ref.owner, ref.repo, ref.number);
    else snprintf(msg, sizeof(msg), "Watching #%u of this project's repository: the agent hears when its CI finishes.", ref.number);
    sessui_flash(msg, false);
}

static void run_review(AgentSession* s, const char* arg) {
    PrRef ref;
    char focus[2048];
    if (!prwatch_parse_review(arg, &ref, focus, sizeof(focus))) return;    // checked when the command was typed
    TurnContext ctx;
    if (!turn_ctx(s, &ctx, "Can't review")) return;
    if (!sess_pr_review(s, &ref, focus, &ctx))
        sessui_flash("Can't review: the account has no key or sign-in. Check it in Accounts.", true);
}

static void run_clear(AgentSession* s) {
    const char* project = project_of(s);
    char id[32] = "";
    if (project) str_copy(id, sizeof(id), project);
    if (!id[0] || !state_new_session(id)) sessui_flash("Couldn't start a new session.", true);
}

static void run_rewind(AgentSession* s, u32 keep, const char* restore) {
    Vec<char> report = {};
    if (sess_rewind(s, keep, &report)) {
        vec_push(&report, '\0');
        chat_transcript_reset();
        if (restore && restore[0]) chat_set_input(restore);
        u32 lines = 0;          // the report has one line per restored / deleted file
        for (const char* p = report.data; p && *p; ++p)
            if (*p == '\n' || !p[1]) ++lines;
        char msg[96];
        if (lines) snprintf(msg, sizeof(msg), "Rewound: %u file%s restored.", lines, lines == 1 ? "" : "s");
        else snprintf(msg, sizeof(msg), "Rewound.");
        sessui_flash(msg, false);
    } else {
        sessui_flash("Rewind failed: stop the running turn first.", true);
    }
    vec_free(&report);
}

// ---- unsend --------------------------------------------------------------------------------------------

namespace {
struct PendingUnsend {
    bool active;
    AgentSession* s;
    u32 keep;
    Vec<char> text;
    AttachFile atts[CHAT_ATT_MAX];
    u32 att_count;
};
}  // namespace

static PendingUnsend s_pending_unsend;

static void clear_pending_unsend() {
    vec_free(&s_pending_unsend.text);
    for (u32 i = 0; i < s_pending_unsend.att_count; ++i) attach_free(&s_pending_unsend.atts[i]);
    s_pending_unsend = {};
}

APP_HOOK(sessui_unsend_shutdown, HOOK_SHUTDOWN) { clear_pending_unsend(); }

static void free_atts(AttachFile* atts, u32 count) {
    for (u32 i = 0; i < count; ++i) {
        attach_free(&atts[i]);
        atts[i] = {};
    }
}

static void extract_msg_contents(const Transcript* t, u32 msg, Vec<char>* text, AttachFile* atts, u32* att_count) {
    *att_count = 0;
    sui_msg_text(t, msg, text);
    if (!t || msg >= t->msgs.count) return;
    for (u32 k = 0; k < t->msgs.data[msg].part_count && *att_count < CHAT_ATT_MAX; ++k) {
        const Part* p = tr_part(t, msg, k);
        if (p->flags & PF_APP_NOTE) continue;
        AttachFile a = {};
        if ((p->kind == PART_IMAGE || p->kind == PART_DOCUMENT) && p->data) {
            const char* data = tr_s(t, p->data);
            const u32 len = (u32)strlen(data);
            if (!len) continue;
            const char* name = p->name ? tr_s(t, p->name) : "";
            const char* mime = p->text ? tr_s(t, p->text) : "";
            a.kind = p->kind == PART_IMAGE ? ATTK_IMAGE : ATTK_PDF;
            str_copy(a.name, sizeof(a.name), name[0] ? name : (p->kind == PART_IMAGE ? "image.png" : "document.pdf"));
            str_copy(a.mime, sizeof(a.mime), mime[0] ? mime : (p->kind == PART_IMAGE ? "image/png" : "application/pdf"));
            buf_append(&a.data, data, len);
            u64 bytes = (u64)(len / 4) * 3;
            if (len >= 4) {
                if (data[len - 1] == '=') --bytes;
                if (data[len - 2] == '=') --bytes;
            }
            a.bytes = bytes;
            if (a.data.data) atts[(*att_count)++] = a;
            else attach_free(&a);
        } else if (p->kind == PART_TEXT && p->name) {
            const char* name = tr_s(t, p->name);
            const char* full = tr_s(t, p->text);
            const char* body = !strncmp(full, "Attached file: ", 15) ? strstr(full, "\n\n") : nullptr;
            body = body ? body + 2 : full;
            char err[128];
            if (attach_text(name[0] ? name : "attachment.txt", body, (u32)strlen(body), &a, err, sizeof(err)))
                atts[(*att_count)++] = a;
        }
    }
}

static void perform_unsend(AgentSession* s, u32 keep, const char* text, AttachFile* atts, u32 att_count) {
    Vec<char> report = {};
    if (sess_rewind(s, keep, &report)) {
        vec_push(&report, '\0');
        chat_transcript_reset();
        const OpenSession* o = open_of(s);
        if (o) chat_draft_restore(o->project, o->id, text, atts, att_count);
        else free_atts(atts, att_count);
        u32 lines = 0;
        for (const char* p = report.data; p && *p; ++p)
            if (*p == '\n' || !p[1]) ++lines;
        char msg[96];
        if (lines) snprintf(msg, sizeof(msg), "Unsent: %u file%s restored.", lines, lines == 1 ? "" : "s");
        else snprintf(msg, sizeof(msg), "Message unsent.");
        sessui_flash(msg, false);
    } else {
        free_atts(atts, att_count);
        sessui_flash("Unsend failed: stop the running turn first.", true);
    }
    vec_free(&report);
}

static void finish_unsend(AgentSession* s, u32 keep, const char* text, AttachFile* atts, u32 att_count) {
    Vec<char> files = {};
    const u32 nfiles = sess_rewind_preview(s, keep, &files);
    if (nfiles > 0) {
        if (s != state_active_session()) {
            if (const OpenSession* o = open_of(s)) state_open_session(o->project, o->id);
        }
        chat_unsend_confirm(s, keep, text, atts, att_count, nfiles, files.data, files.count);
    } else {
        perform_unsend(s, keep, text, atts, att_count);
    }
    vec_free(&files);
}

static void run_unsend(AgentSession* s, u32 keep) {
    clear_pending_unsend();
    Vec<char> text = {};
    AttachFile atts[CHAT_ATT_MAX] = {};
    u32 att_count = 0;
    bool valid = false;
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    if (t && keep < t->msgs.count && sui_is_prompt_msg(t, keep) && keep == sui_last_prompt(t)) {
        valid = true;
        extract_msg_contents(t, keep, &text, atts, &att_count);
    }
    sess_unlock_read(s);
    if (!valid) {
        vec_free(&text);
        free_atts(atts, att_count);
        return;
    }
    if (sess_busy(s)) {
        s_pending_unsend.active = true;
        s_pending_unsend.s = s;
        s_pending_unsend.keep = keep;
        s_pending_unsend.text = text;
        for (u32 i = 0; i < att_count; ++i) s_pending_unsend.atts[i] = atts[i];
        s_pending_unsend.att_count = att_count;
        sess_stop(s);
        app_wake_in(0.05);
        return;
    }
    finish_unsend(s, keep, text.data ? text.data : "", atts, att_count);
    vec_free(&text);
}

void sessui_confirm_unsend(AgentSession* s, u32 keep, const char* restore_text, AttachFile* atts, u32 att_count) {
    if (s && still_open(s) && !sess_busy(s)) perform_unsend(s, keep, restore_text ? restore_text : "", atts, att_count);
    else free_atts(atts, att_count);
}

APP_HOOK(sessui_unsend_frame, HOOK_FRAME) {
    if (!s_pending_unsend.active) return;
    AgentSession* s = s_pending_unsend.s;
    if (!still_open(s)) {
        clear_pending_unsend();
        return;
    }
    if (sess_busy(s)) return;
    const u32 keep = s_pending_unsend.keep;
    Vec<char> text = s_pending_unsend.text;
    AttachFile atts[CHAT_ATT_MAX];
    const u32 att_count = s_pending_unsend.att_count;
    for (u32 i = 0; i < att_count; ++i) atts[i] = s_pending_unsend.atts[i];
    s_pending_unsend = {};
    finish_unsend(s, keep, text.data ? text.data : "", atts, att_count);
    vec_free(&text);
}

// ADE_DEMO_NEW_CHAT=readme: a README.md in the new chat's scratch folder (the replay recording reads it).
static void demo_new_chat() {
    AgentSession* s = state_new_chat();
    char v[16] = "";
    GetEnvironmentVariableA("ADE_DEMO_NEW_CHAT", v, sizeof(v));
    if (!s || strcmp(v, "readme") != 0) return;
    char dir[1024], path[1100];
    sess_lock_read(s);
    char id[SESSION_ID_CAP];
    str_copy(id, sizeof(id), sess_header(s)->id);
    sess_unlock_read(s);
    if (!chats_scratch_dir(id, true, dir, sizeof(dir)) || !path_join(path, sizeof(path), dir, "README.md")) return;
    const char* text = "# Scratch notes\n\nA throwaway folder for this chat: drafts, downloads and one-off scripts.\n";
    file_write_atomic(path, text, (u32)strlen(text));
}

// Dev (screenshots of the real loop, e.g. with --fake-provider): ADE_DEMO_OPEN=1 opens the newest session of the most
// recently used project at start-up, ADE_DEMO_NEW_CHAT=1|readme starts a new chat, ADE_DEMO_SEND=<text> sends a
// message (in a new session of the most recent project unless one is open).
APP_HOOK(sessui_demo_drive, HOOK_FRAME) {
    static u32 s_frame;
    static bool s_done;
    if (s_done) return;
    ++s_frame;
    char text[2048];
    const DWORD n = GetEnvironmentVariableA("ADE_DEMO_SEND", text, sizeof(text));
    const bool send = n > 0 && n < sizeof(text);
    const bool new_chat = demo_env("ADE_DEMO_NEW_CHAT");
    if (!send && !new_chat && !demo_env("ADE_DEMO_OPEN")) {
        s_done = true;
        return;
    }
    if (s_frame == 3 && new_chat) {
        demo_new_chat();
        if (!send) s_done = true;
    } else if (s_frame == 3) {
        const Project* p = nullptr;         // most recently used (with sessions, for ADE_DEMO_OPEN)
        Vec<SessionHeader> list = {}, cand = {};
        for (u32 i = 0; i < g_projects.rows.count; ++i) {
            const Project* q = &g_projects.rows.data[i];
            if (p && q->last_used_ms <= p->last_used_ms) continue;
            if (demo_env("ADE_DEMO_OPEN") && (!session_list(q->id, &cand) || !cand.count)) continue;
            p = q;
            Vec<SessionHeader> t = list;
            list = cand;
            cand = t;
        }
        if (p && list.count) state_open_session(p->id, list.data[0].id);
        else if (p && !state_active_session()) state_new_session(p->id);
        vec_free(&list);
        vec_free(&cand);
        if (!p) s_done = true;
    } else if (s_frame >= 8) {      // once the Chat panel has given the session an account (detection may take a while)
        if (AgentSession* s = send ? state_active_session() : nullptr) {
            sess_lock_read(s);
            const u32 account = sess_settings(s).account;
            sess_unlock_read(s);
            if (!account && s_frame < 1200) return;
            if (!sessui_slash(s, text)) sessui_queue_send(s, text);       // "/compact" etc. as typed
            sessui_flush();
        }
        s_done = true;
    }
}

void sessui_flush() {
    for (u32 i = 0; i < s_op_count; ++i) {
        SessOp* op = &s_ops[i];
        if (still_open(op->s)) {
            if (s_pending_unsend.active && s_pending_unsend.s == op->s &&
                (op->kind == OP_SEND || op->kind == OP_REWIND || op->kind == OP_RETRY || op->kind == OP_COMPACT ||
                 op->kind == OP_CLEAR || op->kind == OP_REVIEW))
                clear_pending_unsend();
            switch (op->kind) {
                case OP_SEND: run_send(op->s, op->text ? op->text : "", op->atts, op->att_count); break;
                case OP_STOP: sess_stop(op->s); break;
                case OP_UNQUEUE: sess_unqueue(op->s, op->keep); break;
                case OP_SEND_NOW: sess_send_now(op->s, op->keep); break;
                case OP_SETTINGS: sess_set_settings(op->s, &op->st); break;
                case OP_PERMISSION: sess_answer_permission(op->s, op->answer, op->text); break;
                case OP_QUESTION: sess_answer_question(op->s, op->text ? op->text : ""); break;
                case OP_REWIND: run_rewind(op->s, op->keep, op->text); break;
                case OP_UNSEND: run_unsend(op->s, op->keep); break;
                case OP_RETRY: run_retry(op->s); break;
                case OP_COMPACT: run_compact(op->s, op->text ? op->text : ""); break;
                case OP_CLEAR: run_clear(op->s); break;
                case OP_WATCH: run_watch(op->s, op->text ? op->text : ""); break;
                case OP_REVIEW: run_review(op->s, op->text ? op->text : ""); break;
            }
        }
        free(op->text);
        op->text = nullptr;
        for (u32 k = 0; k < op->att_count; ++k) attach_free(&op->atts[k]);
        free(op->atts);
        op->atts = nullptr;
        op->att_count = 0;
    }
    s_op_count = 0;
}
