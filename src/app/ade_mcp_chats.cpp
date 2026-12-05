// ade chat tools, part 1: the tool table, chat_list, chat_new (start another agent), chat_send, attachments.
#include "app/ade_mcp_chats.h"
#include "agent/fsutil.h"
#include "app/chat_internal.h"
#include "app/model_catalog.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "zc/str.h"
#include "llm/models.h"
#include "project/chats.h"
#include "project/session_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHAT_PROP "\"chat\":{\"type\":\"string\",\"description\":\"Chat reference \\\"<project>/<session id>\\\" from chat_list / chat_new\"}"
#define ATT_PROP "\"attachments\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"maxItems\":16,\"description\":\"Absolute paths of " \
    "files to attach (inside your folders unless you are in full mode): images / PDFs are shown to the model, text " \
    "files included, other files and folders named by path\"}"

static const McpToolDef TOOLS[] = {
    { "chat_list",
      "List the app's agent chats: the open ones (tabs) with their state, then saved ones, newest first. Each line "
      "starts with the chat reference \"<project>/<session id>\" the other chat_* tools take; (you) marks your own "
      "chat, (yours) chats you started.",
      "{\"type\":\"object\",\"properties\":{"
      "\"project\":{\"type\":\"string\",\"description\":\"Only this project id, or \\\"chats\\\" for chats without a project (default: all)\"},"
      "\"query\":{\"type\":\"string\",\"description\":\"Only chats whose title (or project name) contains this, case-insensitive; archived ones too unless archived=false\"},"
      "\"archived\":{\"type\":\"boolean\",\"description\":\"Include archived chats\"},"
      "\"limit\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":200,\"description\":\"Saved chats to list (default 30)\"}},"
      "\"additionalProperties\":false}",
      ade_tool_chat_list, MCP_TOOL_READONLY },
    { "chat_new",
      "Start another agent in a new chat tab and give it a task: any account / model the user has (API models, Claude "
      "Code, Codex, Antigravity), in a project or as a project-less chat. It runs in parallel with you; its final "
      "message is what chat_wait / chat_read return. Use it for independent or long pieces of work, a second opinion "
      "from another model, or work in another project; write a self-contained prompt (it doesn't see your "
      "conversation). Its permission mode is at most yours. settings_get lists accounts and models.",
      "{\"type\":\"object\",\"properties\":{"
      "\"prompt\":{\"type\":\"string\",\"minLength\":1,\"description\":\"The task, self-contained\"},"
      "\"project\":{\"type\":\"string\",\"description\":\"Project id from project_list, or \\\"chats\\\" (default: your project)\"},"
      "\"title\":{\"type\":\"string\",\"description\":\"Tab title (default: from the prompt)\"},"
      "\"account\":{\"type\":\"string\",\"description\":\"Account id or label (default: the project's default)\"},"
      "\"model\":{\"type\":\"string\",\"description\":\"Model id (default: the account's default)\"},"
      "\"effort\":{\"type\":\"string\",\"enum\":[\"none\",\"minimal\",\"low\",\"medium\",\"high\",\"xhigh\",\"max\"]},"
      "\"mode\":{\"type\":\"string\",\"enum\":[\"plan\",\"ask\",\"auto-edit\",\"full\"],\"description\":\"Permission mode (default: the project's, lowered to what you may give)\"},"
      ATT_PROP ","
      "\"wait\":{\"type\":\"boolean\",\"description\":\"Wait for it to finish (up to timeout_s) and return its reply\"},"
      "\"timeout_s\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":600,\"description\":\"With wait (default 50)\"}},"
      "\"required\":[\"prompt\"],\"additionalProperties\":false}",
      ade_tool_chat_new, 0 },
    { "chat_send",
      "Send a message to a chat (opens it as a background tab when needed). While it is running the message is "
      "queued for after its current turn; when it waits for an answer to a question, the text answers it. Only the "
      "user can approve its permission requests. Give text, attachments or both.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ",\"text\":{\"type\":\"string\"}," ATT_PROP "},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      ade_tool_chat_send, 0 },
    { "chat_wait",
      "Wait until chats finish their turn (or need the user) and return their state and final reply. Returns early "
      "after timeout_s with the current state: call again to keep waiting.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
      "\"chats\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"minItems\":1,\"maxItems\":8,\"description\":\"Several chats\"},"
      "\"any\":{\"type\":\"boolean\",\"description\":\"Return when the first one finishes (default: all)\"},"
      "\"timeout_s\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":600,\"description\":\"Default 50\"},"
      "\"max_chars\":{\"type\":\"integer\",\"minimum\":500,\"maximum\":100000,\"description\":\"Reply text budget (default 12000)\"}},"
      "\"additionalProperties\":false}",
      ade_tool_chat_wait, MCP_TOOL_READONLY },
    { "chat_read",
      "Read a chat: its state, settings and its last messages (text, one line per tool call / result). Open chats "
      "also show their todo list, usage / cost / context fill, background shells and queued messages.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
      "\"details\":{\"type\":\"boolean\",\"description\":\"Todos, usage, background shells, queue (default true)\"},"
      "\"messages\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":100,\"description\":\"How many of the last messages (default 6)\"},"
      "\"max_chars\":{\"type\":\"integer\",\"minimum\":1000,\"maximum\":200000,\"description\":\"Default 16000\"}},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      ade_tool_chat_read, MCP_TOOL_READONLY },
    { "chat_stop", "Stop a chat's running turn.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP "},\"required\":[\"chat\"],\"additionalProperties\":false}",
      ade_tool_chat_stop, 0 },
    { "chat_update",
      "Change a chat: title, pinned / archived (archiving closes its tab), open as a tab or close its tab (a running "
      "turn goes on without one; the chat closes when it ends), move it to another project or to \"chats\" (it "
      "must not be running; its next turn works in the new folder), and for open chats the "
      "account / model / effort / permission mode of its next turns (mode at most yours).",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ",\"title\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":200},"
      "\"pinned\":{\"type\":\"boolean\"},\"archived\":{\"type\":\"boolean\"},\"open\":{\"type\":\"boolean\"},"
      "\"project\":{\"type\":\"string\",\"description\":\"Move the chat to this project id (project_list), or \\\"chats\\\" for no project\"},"
      "\"account\":{\"type\":\"string\"},\"model\":{\"type\":\"string\"},"
      "\"effort\":{\"type\":\"string\",\"enum\":[\"none\",\"minimal\",\"low\",\"medium\",\"high\",\"xhigh\",\"max\"]},"
      "\"mode\":{\"type\":\"string\",\"enum\":[\"plan\",\"ask\",\"auto-edit\",\"full\"]}},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      ade_tool_chat_update, 0 },
};

ADE_MCP_TOOLS(chats, TOOLS, 0,
              "chat_* manage the app's agent chats (tabs): chat_new starts another agent on a task (any account / "
              "model, Claude Code / Codex too) and chat_wait collects its reply; chat_list / chat_read / chat_send / "
              "chat_stop / chat_update / chat_rewind / chat_retry / chat_compact / chat_queue / chat_tasks / chat_delete "
              "for the rest; chat_changes* show and revert a chat's file edits. notify, open_file and panel_show show "
              "things to the user. project_* and settings_* manage projects and app settings.")

// ---- shared -----------------------------------------------------------------------------------------------

void ade_chat_ref(const char* project, const char* id, char* out, u32 cap) { snprintf(out, cap, "%s/%s", project, id); }

void ade_chat_line(AdeReq* r, const AdeCaller* c, const SessionHeader* h, AgentSession* s) {
    char ref[ADE_REF_CAP], state[400] = "closed", when[32];
    ade_chat_ref(h->project, h->id, ref, sizeof(ref));
    if (s) {
        bool done;
        ade_chat_state(s, state, sizeof(state), &done, ade_chat_readable(c, h->project, h->id));
    }
    ade_ms_text(h->mtime_ms ? h->mtime_ms : h->created_ms, when, sizeof(when));
    const Account* a = acct_find((const AcctTable*)&g_accounts, h->account);
    ade_printf(r, "- %s \"%s\" [%s] %s / %s / %s / mode %s", ref, h->title[0] ? h->title : "(untitled)", state,
               a ? a->label : "no account", h->model[0] ? h->model : "default model", effort_id(h->effort),
               h->mode[0] ? h->mode : "ask");
    if (!s && when[0]) ade_printf(r, " / %s", when);
    if (s) {
        const i32 open = sessui_find_open(h->project, h->id);
        if (open >= 0 && g_sessions.open[open].background) ade_printf(r, " (tab closed: closes when done)");
    }
    if (h->flags & SESSION_PINNED) ade_printf(r, " (pinned)");
    if (h->flags & SESSION_ARCHIVED) ade_printf(r, " (archived)");
    if (c->s && !strcmp(c->project, h->project) && !strcmp(c->id, h->id)) ade_printf(r, " (you)");
    else if (ade_spawned_by(h->project, h->id, c)) ade_printf(r, " (yours)");
    ade_printf(r, "\n");
}

// Header of an open session with its current settings.
void ade_open_header(AgentSession* s, SessionHeader* h) {
    sess_lock_read(s);
    *h = *sess_header(s);
    const SessionSettings st = sess_settings(s);
    sess_unlock_read(s);
    h->account = st.account;
    str_copy(h->model, sizeof(h->model), st.model);
    h->effort = st.effort;
    str_copy(h->mode, sizeof(h->mode), perm_mode_name(st.mode));
}

bool ade_parse_effort(AdeReq* r, const char* s, u8* out) {
    *out = effort_from_id(s);
    if (*out == EFF_DEFAULT && strcmp(s, "default")) return ade_errorf(r, "Unknown effort \"%s\".", s);
    return true;
}

bool ade_check_model(AdeReq* r, u32 account, const char* model) {
    CatalogEntry e[64];
    const u32 n = catalog_models(account, e, 64);
    if (!n) return true;        // nothing known yet: the provider decides
    for (u32 i = 0; i < n; ++i)
        if (e[i].caps && e[i].caps->id && (!strcmp(e[i].caps->id, model) || str_starts_with(model, e[i].caps->id))) return true;
    ade_errorf(r, "The account has no model \"%s\". Its models:", model);
    for (u32 i = 0; i < n && i < 30; ++i)
        if (e[i].caps && e[i].caps->id) ade_printf(r, " %s", e[i].caps->id);
    return false;
}

bool ade_send_to(AdeReq* r, const char* project, const char* id, AgentSession* s, const char* text, const AdeAtts* atts) {
    const SessionSettings st = [&] {
        sess_lock_read(s);
        const SessionSettings x = sess_settings(s);
        sess_unlock_read(s);
        return x;
    }();
    TurnContext ctx;
    if (!state_turn_context(project, id, st.account, &ctx))
        return ade_errorf(r, "Can't send to %s/%s: its account or project folder is missing.", project, id);
    Attachment views[ADE_ATT_MAX];
    const u32 n = atts ? atts->count : 0;
    for (u32 i = 0; i < n; ++i) views[i] = attach_view(&atts->files[i]);
    if (!sess_send(s, text, n ? views : nullptr, n, &ctx))
        return ade_errorf(r, "Can't send to %s/%s: its account has no key or sign-in.", project, id);
    return true;
}

// ---- chat_list --------------------------------------------------------------------------------------------

// The sidebar's session search (projects_panel.cpp): the title ("Untitled" when none) or the project's name.
static bool list_hit(const char* query, const char* project, const SessionHeader* h) {
    if (!query[0] || sui_title_matches(h->title[0] ? h->title : "Untitled", query)) return true;
    const Project* p = chats_is(project) ? nullptr : projects_find(&g_projects, project);
    return sui_title_matches(p ? p->name : "Chats", query);
}

static void list_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    const char* only = ade_str(r, "project");
    if (only[0] && !chats_is(only) && !projects_find(&g_projects, only)) {
        ade_errorf(r, "There is no project %s (project_list shows them).", only);
        return;
    }
    const char* query = ade_str(r, "query");
    const bool archived = ade_bool(r, "archived", query[0] != 0);    // as in the sidebar: a search finds archived ones too
    i64 limit = ade_int(r, "limit", 30);
    if (limit < 1) limit = 1;
    if (limit > 200) limit = 200;
    u32 open = 0;
    for (u32 i = 0; i < g_sessions.count; ++i) {
        if (only[0] && strcmp(g_sessions.open[i].project, only)) continue;
        SessionHeader h;
        ade_open_header(g_sessions.open[i].s, &h);
        if (!list_hit(query, g_sessions.open[i].project, &h)) continue;
        if (!open++) ade_printf(r, "Open chats:\n");
        ade_chat_line(r, &c, &h, g_sessions.open[i].s);
    }
    Vec<SessionHeader> all = {}, one = {};
    auto collect = [&](const char* project) {
        one.count = 0;
        session_list(project, &one);
        for (u32 i = 0; i < one.count; ++i) {
            const SessionHeader* h = &one.data[i];
            if ((h->flags & SESSION_ARCHIVED) && !archived) continue;
            if (sessui_find_open(project, h->id) >= 0 || !list_hit(query, project, h)) continue;
            SessionHeader* d = vec_push(&all);
            if (d) {
                *d = *h;
                str_copy(d->project, sizeof(d->project), project);
            }
        }
    };
    if (!only[0] || chats_is(only)) collect(CHATS_ID);
    for (u32 i = 0; i < g_projects.rows.count; ++i)
        if (!only[0] || !strcmp(g_projects.rows.data[i].id, only)) collect(g_projects.rows.data[i].id);
    qsort(all.data, all.count, sizeof(SessionHeader), [](const void* a, const void* b) {
        const u64 x = ((const SessionHeader*)a)->mtime_ms, y = ((const SessionHeader*)b)->mtime_ms;
        return x < y ? 1 : x > y ? -1 : 0;
    });
    if (all.count) ade_printf(r, "%sSaved chats (not open), newest first:\n", open ? "\n" : "");
    for (u32 i = 0; i < all.count && i < (u32)limit; ++i) ade_chat_line(r, &c, &all.data[i], nullptr);
    if (all.count > (u32)limit) ade_printf(r, "(%u more: raise limit)\n", all.count - (u32)limit);
    if (!open && !all.count) ade_printf(r, "No chats%s%s.", only[0] ? " in that project" : "", query[0] ? " match that query" : "");
    vec_free(&all);
    vec_free(&one);
}

void ade_tool_chat_list(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, list_ui);
    ade_finish(&r, out);
}

// ---- chat_new ---------------------------------------------------------------------------------------------

namespace {
struct NewOut {
    const AdeAtts* atts;        // null: none
    char project[20], id[32];
};
}  // namespace

static void new_ui(AdeReq* r) {
    NewOut* no = (NewOut*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    if (!ade_atts_allowed(r, &c, no->atts)) return;
    if (c.depth + 1 > ADE_SPAWN_DEPTH_MAX) {
        ade_errorf(r, "Not allowed: chats started by agents may only go %u levels deep. Do this yourself.", ADE_SPAWN_DEPTH_MAX);
        return;
    }
    if (ade_spawn_running() >= ADE_SPAWN_RUNNING_MAX) {
        ade_errorf(r, "%u agent-started chats are already running: wait for some (chat_wait) or stop them first.", ADE_SPAWN_RUNNING_MAX);
        return;
    }
    const char* project = ade_str(r, "project");
    if (!project[0]) project = c.s ? c.project : CHATS_ID;
    SessionSettings st;
    if (!state_session_defaults(project, &st)) {
        ade_errorf(r, "There is no project %s (project_list shows them).", project);
        return;
    }
    if (ade_str(r, "account")[0]) {
        const Account* a = ade_find_account(r, ade_str(r, "account"));
        if (!a) return;
        st.account = a->id;
        st.model[0] = 0;
        st.effort = EFF_DEFAULT;
    }
    if (!acct_find((const AcctTable*)&g_accounts, st.account)) {
        ade_errorf(r, "No account to run it on: give `account` (settings_get lists them).");
        return;
    }
    if (ade_str(r, "model")[0]) {
        if (!ade_check_model(r, st.account, ade_str(r, "model"))) return;
        str_copy(st.model, sizeof(st.model), ade_str(r, "model"));
        if (!ade_has(r, "effort")) st.effort = EFF_DEFAULT;
    }
    if (ade_has(r, "effort") && !ade_parse_effort(r, ade_str(r, "effort"), &st.effort)) return;
    state_settings_resolve(&st);
    u8 want = PERM_MODE_COUNT;
    if (ade_has(r, "mode") && !perm_mode_parse(ade_str(r, "mode"), &want)) {
        ade_errorf(r, "Unknown mode \"%s\".", ade_str(r, "mode"));
        return;
    }
    AdeScope scope;
    ade_scope_of(project, st.mode, &scope);
    bool lowered;
    if (!ade_check_mode(r, &c, &scope, want, &st.mode, &lowered)) return;

    AgentSession* s = state_create_session(project, &st, false);
    if (!s) {
        ade_errorf(r, "Couldn't create the chat (too many open tabs? close some with chat_update open=false).");
        return;
    }
    const SessionHeader* h = sess_header(s);       // id / project never change: no lock needed for these
    str_copy(no->project, sizeof(no->project), project);
    str_copy(no->id, sizeof(no->id), h->id);
    char title[200];
    const char* prompt = ade_str(r, "prompt");
    if (ade_str(r, "title")[0]) {
        str_copy(title, sizeof(title), ade_str(r, "title"));
    } else {
        u32 n = 0;
        for (; prompt[n] && prompt[n] != '\n' && n < 60; ++n) title[n] = prompt[n];
        while (n && ((u8)title[n] & 0xC0) == 0x80) --n;     // never cut inside a character
        title[n] = 0;
    }
    sess_set_title(s, title);
    prj_sessions_invalidate(project);

    char ref[ADE_REF_CAP], parent[ADE_REF_CAP] = "";
    ade_chat_ref(project, h->id, ref, sizeof(ref));
    if (c.s) ade_chat_ref(c.project, c.id, parent, sizeof(parent));
    Vec<char> text = {};
    if (parent[0])
        buf_printf(&text, "[Started by the agent in chat %s through Overseer's chat tools: do the task below; your final "
                          "message is returned to that agent.]\n\n", parent);
    else
        buf_printf(&text, "[Started by another agent through Overseer's chat tools: do the task below; your final message "
                          "is returned to it.]\n\n");
    buf_append(&text, prompt, (u32)strlen(prompt));
    buf_append(&text, "", 1);
    const bool sent = ade_send_to(r, project, h->id, s, text.data, no->atts);
    vec_free(&text);
    if (!sent) return;
    ade_spawn_note(project, h->id, &c);
    const Account* a = acct_find((const AcctTable*)&g_accounts, st.account);
    ade_printf(r, "Started chat %s \"%s\" on %s / %s / %s / mode %s", ref, title, a ? a->label : "?", st.model[0] ? st.model : "default model",
               effort_id(st.effort), perm_mode_name(st.mode));
    if (no->atts) ade_printf(r, " with %u attachment%s", no->atts->count, no->atts->count == 1 ? "" : "s");
    ade_printf(r, ".%s\n", lowered ? " (Mode lowered to what your session may give.)" : "");
}

void ade_tool_chat_new(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    NewOut no = {};
    AdeAtts* atts = nullptr;
    if (!ade_str(&r, "prompt")[0]) {
        ade_errorf(&r, "chat_new needs a prompt.");
    } else if (ade_atts_load(&r, &atts)) {
        no.atts = atts;
        r.data = &no;
        if (ade_run(&r, new_ui) && ade_bool(&r, "wait", false)) {
            ade_atts_free(atts);        // sent (sess_send copied them): free before the long wait
            atts = nullptr;
            char ref[ADE_REF_CAP];
            ade_chat_ref(no.project, no.id, ref, sizeof(ref));
            ade_wait_chats(&r, &ref, 1, false, (u32)ade_int(&r, "timeout_s", 50), (u32)ade_int(&r, "max_chars", 12000));
        }
    }
    ade_atts_free(atts);
    ade_finish(&r, out);
}

// ---- chat_send --------------------------------------------------------------------------------------------

static void send_ui(AdeReq* r) {
    const AdeAtts* atts = (const AdeAtts*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    if (!ade_atts_allowed(r, &c, atts)) return;
    char project[20], id[32];
    i32 open;
    if (!ade_find_chat(r, ade_str(r, "chat"), project, id, &open)) return;
    if (c.s && !strcmp(project, c.project) && !strcmp(id, c.id)) {
        ade_errorf(r, "That is your own chat.");
        return;
    }
    AgentSession* s = open >= 0 ? g_sessions.open[open].s : state_open_session(project, id, false);
    if (!s) {
        ade_errorf(r, "Couldn't open %s/%s (too many open tabs?).", project, id);
        return;
    }
    sess_lock_read(s);
    const SessionSettings st = sess_settings(s);
    const u8 state = sess_status(s)->state;
    sess_unlock_read(s);
    AdeScope scope;
    ade_scope_of_chat(project, id, st.mode, &c, &scope);
    char why[256];
    if (!delegate_allowed(&c.scope.d, &scope.d, why, sizeof(why))) {
        ade_errorf(r, "Not allowed: %s. Ask the user, or lower that chat's mode first (only the user can).", why);
        return;
    }
    const char* text = ade_str(r, "text");
    if (state == SS_PERMISSION) {
        ade_errorf(r, "%s/%s waits for the user to approve a tool call; only the user can answer that.", project, id);
        return;
    }
    if (state == SS_QUESTION) {
        if (atts || !text[0]) {
            ade_errorf(r, "%s/%s waits for an answer to its question: send the answer as text, without attachments.", project, id);
            return;
        }
        sess_answer_question(s, text);
        ade_printf(r, "Answered its question.");
        return;
    }
    const bool busy = sess_busy(s);
    if (ade_send_to(r, project, id, s, text, atts)) ade_printf(r, busy ? "Queued: it runs after the chat's current turn." : "Sent.");
}

void ade_tool_chat_send(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    AdeAtts* atts = nullptr;
    if (ade_atts_load(&r, &atts)) {
        if (!ade_str(&r, "text")[0] && !atts) {
            ade_errorf(&r, "chat_send needs text or attachments.");
        } else {
            r.data = atts;
            ade_run(&r, send_ui);
        }
    }
    ade_atts_free(atts);
    ade_finish(&r, out);
}

// ---- attachments ------------------------------------------------------------------------------------------

static bool is_sep(char c) { return c == '\\' || c == '/'; }
static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// `in` (an agent's path) as the local path to read, or false with `why`. Lexical checks first: UNC / device paths
// are refused before anything touches them. Outside full mode the path must lie inside one of the caller's folders
// by name and still with links followed (fs_confine: a junction in the project may point anywhere); `out` is then
// the confined path, so what is read is what was checked.
static bool att_path(const AdeScope* caller, const char* in, char* out, u32 cap, char* why, u32 wcap) {
    if (is_sep(in[0]) && is_sep(in[1])) {
        snprintf(why, wcap, "%.300s is a network or device path: only local files can be attached", in);
        return false;
    }
    const bool drive = is_alpha(in[0]) && in[1] == ':' && is_sep(in[2]);
    const bool git_bash = in[0] == '/' && is_alpha(in[1]) && (in[2] == '/' || !in[2]);     // "/c/x"
    char lex[PATH_CAP], norm[PATH_CAP];
    if (!drive && !git_bash) {
        snprintf(why, wcap, "\"%.300s\" is not an absolute path", in);
        return false;
    }
    if (!path_resolve("C:\\", in, lex, sizeof(lex)) || !project_normalize_path(lex, norm, sizeof(norm)) ||
        is_sep(norm[0]) || strlen(norm) >= cap) {     // "C:\x\CON" normalizes to the device "\\.\CON"
        snprintf(why, wcap, "\"%.300s\" is not a local file path", in);
        return false;
    }
    if (caller->d.mode == PERM_FULL) {
        str_copy(out, cap, norm);
        return true;
    }
    for (u32 i = 0; i < caller->d.root_count; ++i)
        if (path_inside(norm, caller->d.roots[i]) && fs_confine(caller->d.roots[i], norm, out, cap)) return true;
    snprintf(why, wcap, "%.300s is outside your session's folders (only full mode attaches any file)", norm);
    return false;
}

static void atts_scope_ui(AdeReq* r) {
    AdeAtts* a = (AdeAtts*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    a->caller = c.scope;
    for (u32 i = 0; i < PROJECT_ROOTS_MAX; ++i) a->caller.ptrs[i] = a->caller.roots[i];      // point into the copy
    a->caller.d.roots = a->caller.ptrs;
}

void ade_atts_free(AdeAtts* a) {
    if (!a) return;
    for (u32 i = 0; i < a->count; ++i) attach_free(&a->files[i]);
    free(a);
}

bool ade_atts_load(AdeReq* r, AdeAtts** out) {
    *out = nullptr;
    const u32 arr = json_get(r->a, r->o, "attachments");
    if (arr == JSON_NONE || json_kind(r->a, arr) == JSON_NULL) return true;
    if (json_kind(r->a, arr) != JSON_ARRAY) return ade_errorf(r, "`attachments` must be an array of absolute file paths.");
    u32 n = 0;
    for (u32 k = json_node(r->a, arr)->first; k != JSON_NONE; k = json_node(r->a, k)->next, ++n)
        if (json_kind(r->a, k) != JSON_STRING || !json_str(r->a, k)[0]) return ade_errorf(r, "`attachments` must be an array of absolute file paths.");
    if (n > ADE_ATT_MAX) return ade_errorf(r, "At most %u attachments per message.", ADE_ATT_MAX);
    if (!n) return true;
    AdeAtts* a = (AdeAtts*)calloc(1, sizeof(AdeAtts));
    if (!a) return ade_errorf(r, "Out of memory.");
    void* saved = r->data;
    r->data = a;
    const bool ran = ade_run(r, atts_scope_ui);
    r->data = saved;
    u32 i = 0;
    for (u32 k = json_node(r->a, arr)->first; ran && k != JSON_NONE && !r->error; k = json_node(r->a, k)->next, ++i) {
        const char* in = json_str(r->a, k);
        char why[512] = "";
        if (!att_path(&a->caller, in, a->paths[i], sizeof(a->paths[i]), why, sizeof(why))) {
            ade_errorf(r, "Not attached: %s.", why);
        } else if (!chat_att_load(a->paths[i], &a->files[i], why, sizeof(why))) {
            attach_free(&a->files[i]);
            ade_errorf(r, "Couldn't attach %s: %s.", a->paths[i], why[0] ? why : "unreadable");
        } else {
            a->count = i + 1;
        }
    }
    if (!ran || r->error) {
        ade_atts_free(a);
        return false;
    }
    *out = a;
    return true;
}

bool ade_atts_allowed(AdeReq* r, const AdeCaller* c, const AdeAtts* a) {
    if (!a || c->scope.d.mode == PERM_FULL) return true;
    for (u32 i = 0; i < a->count; ++i) {
        bool inside = false;
        for (u32 k = 0; k < c->scope.d.root_count && !inside; ++k) inside = path_inside(a->paths[i], c->scope.d.roots[k]);
        if (!inside) return ade_errorf(r, "Not allowed: %s is outside your session's folders (only full mode attaches any file).", a->paths[i]);
    }
    return true;
}
