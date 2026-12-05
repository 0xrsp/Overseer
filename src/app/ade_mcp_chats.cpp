// ade chat tools, part 1: the tool table, chat_list, chat_new (start another agent), chat_send.
#include "app/ade_mcp_chats.h"
#include "app/model_catalog.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "zc/str.h"
#include "llm/models.h"
#include "project/chats.h"
#include "project/session_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHAT_PROP "\"chat\":{\"type\":\"string\",\"description\":\"Chat reference \\\"<project>/<session id>\\\" from chat_list / chat_new\"}"

static const McpToolDef TOOLS[] = {
    { "chat_list",
      "List the app's agent chats: the open ones (tabs) with their state, then saved ones, newest first. Each line "
      "starts with the chat reference \"<project>/<session id>\" the other chat_* tools take; (you) marks your own "
      "chat, (yours) chats you started.",
      "{\"type\":\"object\",\"properties\":{"
      "\"project\":{\"type\":\"string\",\"description\":\"Only this project id, or \\\"chats\\\" for chats without a project (default: all)\"},"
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
      "\"wait\":{\"type\":\"boolean\",\"description\":\"Wait for it to finish (up to timeout_s) and return its reply\"},"
      "\"timeout_s\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":600,\"description\":\"With wait (default 50)\"}},"
      "\"required\":[\"prompt\"],\"additionalProperties\":false}",
      ade_tool_chat_new, 0 },
    { "chat_send",
      "Send a message to a chat (opens it as a background tab when needed). While it is running the message is "
      "queued for after its current turn; when it waits for an answer to a question, the text answers it. Only the "
      "user can approve its permission requests.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ",\"text\":{\"type\":\"string\",\"minLength\":1}},"
      "\"required\":[\"chat\",\"text\"],\"additionalProperties\":false}",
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
      "Read a chat: its state, settings and its last messages (text, one line per tool call / result).",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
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
              "chat_stop / chat_update for the rest. project_* and settings_* manage projects and app settings.")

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

bool ade_send_to(AdeReq* r, const char* project, const char* id, AgentSession* s, const char* text) {
    const SessionSettings st = [&] {
        sess_lock_read(s);
        const SessionSettings x = sess_settings(s);
        sess_unlock_read(s);
        return x;
    }();
    TurnContext ctx;
    if (!state_turn_context(project, id, st.account, &ctx))
        return ade_errorf(r, "Can't send to %s/%s: its account or project folder is missing.", project, id);
    if (!sess_send(s, text, nullptr, 0, &ctx))
        return ade_errorf(r, "Can't send to %s/%s: its account has no key or sign-in.", project, id);
    return true;
}

// ---- chat_list --------------------------------------------------------------------------------------------

namespace {
struct Saved {
    SessionHeader h;
};
}  // namespace

static void list_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    const char* only = ade_str(r, "project");
    if (only[0] && !chats_is(only) && !projects_find(&g_projects, only)) {
        ade_errorf(r, "There is no project %s (project_list shows them).", only);
        return;
    }
    const bool archived = ade_bool(r, "archived", false);
    i64 limit = ade_int(r, "limit", 30);
    if (limit < 1) limit = 1;
    if (limit > 200) limit = 200;
    u32 open = 0;
    for (u32 i = 0; i < g_sessions.count; ++i) {
        if (only[0] && strcmp(g_sessions.open[i].project, only)) continue;
        if (!open++) ade_printf(r, "Open chats:\n");
        SessionHeader h;
        ade_open_header(g_sessions.open[i].s, &h);
        ade_chat_line(r, &c, &h, g_sessions.open[i].s);
    }
    Vec<SessionHeader> all = {}, one = {};
    auto collect = [&](const char* project) {
        one.count = 0;
        session_list(project, &one);
        for (u32 i = 0; i < one.count; ++i) {
            const SessionHeader* h = &one.data[i];
            if ((h->flags & SESSION_ARCHIVED) && !archived) continue;
            if (sessui_find_open(project, h->id) >= 0) continue;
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
    if (!open && !all.count) ade_printf(r, "No chats%s.", only[0] ? " in that project" : "");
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
    char project[20], id[32];
};
}  // namespace

static void new_ui(AdeReq* r) {
    NewOut* no = (NewOut*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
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
    ade_spawn_note(project, h->id, &c);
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
    const bool sent = ade_send_to(r, project, h->id, s, text.data);
    vec_free(&text);
    if (!sent) return;
    const Account* a = acct_find((const AcctTable*)&g_accounts, st.account);
    ade_printf(r, "Started chat %s \"%s\" on %s / %s / %s / mode %s.%s\n", ref, title, a ? a->label : "?", st.model[0] ? st.model : "default model",
               effort_id(st.effort), perm_mode_name(st.mode),
               lowered ? " (Mode lowered to what your session may give.)" : "");
}

void ade_tool_chat_new(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    NewOut no = {};
    r.data = &no;
    if (!ade_str(&r, "prompt")[0]) ade_errorf(&r, "chat_new needs a prompt.");
    else if (ade_run(&r, new_ui) && ade_bool(&r, "wait", false)) {
        char ref[ADE_REF_CAP];
        ade_chat_ref(no.project, no.id, ref, sizeof(ref));
        ade_wait_chats(&r, &ref, 1, false, (u32)ade_int(&r, "timeout_s", 50), (u32)ade_int(&r, "max_chars", 12000));
    }
    ade_finish(&r, out);
}

// ---- chat_send --------------------------------------------------------------------------------------------

static void send_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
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
        sess_answer_question(s, text);
        ade_printf(r, "Answered its question.");
        return;
    }
    const bool busy = sess_busy(s);
    if (ade_send_to(r, project, id, s, text)) ade_printf(r, busy ? "Queued: it runs after the chat's current turn." : "Sent.");
}

void ade_tool_chat_send(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, send_ui);
    ade_finish(&r, out);
}
