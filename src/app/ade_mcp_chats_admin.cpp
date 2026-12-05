// ade chat tools, part 3: what the GUI does to a chat besides talking to it. chat_delete (the panel's Delete…),
// chat_rewind (Rewind to here… / /rewind), chat_retry (/retry), chat_compact (/compact), chat_queue (the prompts
// waiting for the running turn) and chat_tasks (its background shells). Authority as in ade_mcp_chats*.cpp: reading
// needs ade_chat_readable, changing a chat needs what chat_send needs (delegate_allowed at the chat's mode).
#include "app/ade_mcp_chats.h"
#include "acct/harness_detect.h"
#include "agent/bgjobs.h"
#include "agent/replay.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "zc/pathsafe.h"
#include "zc/str.h"
#include "project/chats.h"
#include <stdio.h>
#include <string.h>

#define CHAT_PROP "\"chat\":{\"type\":\"string\",\"description\":\"Chat reference \\\"<project>/<session id>\\\" from chat_list / chat_new\"}"

static void tool_delete(void*, const JsonDoc*, u32, McpToolResult*);
static void tool_rewind(void*, const JsonDoc*, u32, McpToolResult*);
static void tool_retry(void*, const JsonDoc*, u32, McpToolResult*);
static void tool_compact(void*, const JsonDoc*, u32, McpToolResult*);
static void tool_queue(void*, const JsonDoc*, u32, McpToolResult*);
static void tool_tasks(void*, const JsonDoc*, u32, McpToolResult*);

static const McpToolDef TOOLS[] = {
    { "chat_delete",
      "Delete a saved chat for good: its transcript, its checkpoints and (for a project-less chat) its scratch folder. "
      "Files in the project aren't changed. Irreversible: archiving (chat_update archived=true) is the reversible way "
      "to tidy up. Only chats you started, or any chat in full mode; never your own; stop a running chat first.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
      "\"keep_scratch\":{\"type\":\"boolean\",\"description\":\"Project-less chats: keep its scratch folder on disk (default: deleted)\"}},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      tool_delete, 0 },
    { "chat_rewind",
      "Rewind another chat to before one of its prompts, like the user's \"Rewind to here\": that prompt and everything "
      "after it are removed, and files its agent changed since then are restored from checkpoints (effects of shell "
      "commands aren't undone). Use preview=true first: it lists the recent prompts, what would be removed and which "
      "files restored, without changing anything. Not while the chat runs; not your own chat.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
      "\"message\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":10000,\"description\":\"Which prompt (user message with "
      "text) to rewind to, counted back from the newest: 1 = the last prompt (default), 2 = the one before, ... That prompt "
      "and everything after it are removed. preview shows the numbers.\"},"
      "\"preview\":{\"type\":\"boolean\",\"description\":\"Only show what would happen (default false)\"}},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      tool_rewind, 0 },
    { "chat_retry",
      "Run a chat's failed turn again (like /retry): only when its last turn ended with an error (chat_list / chat_read "
      "show \"stopped with an error\"), e.g. after a rate limit or network failure. Not for Claude Code / Codex chats.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP "},\"required\":[\"chat\"],\"additionalProperties\":false}",
      tool_retry, 0 },
    { "chat_compact",
      "Summarize a chat's conversation so far and let it continue from the summary (like /compact), freeing its "
      "context. While it runs, the compaction is queued for after its current turn. Not for Claude Code / Codex chats "
      "(they manage their own context).",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
      "\"focus\":{\"type\":\"string\",\"maxLength\":2000,\"description\":\"What the summary should keep in particular\"}},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      tool_compact, 0 },
    { "chat_queue",
      "The prompts (and compactions) queued in a chat while its turn runs: list them, remove one, or send one now "
      "(stops the running turn; the rest of the queue runs after it).",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
      "\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"remove\",\"send_now\"],\"description\":\"Default list\"},"
      "\"id\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"Queued item id from list (remove / send_now)\"}},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      tool_queue, 0 },
    { "chat_tasks",
      "A chat's background shell tasks (shell with run_in_background): list them, read one's output (the end of it), "
      "or stop one (ends its whole process tree). Claude Code / Codex chats run their background shells themselves "
      "and have none here.",
      "{\"type\":\"object\",\"properties\":{" CHAT_PROP ","
      "\"action\":{\"type\":\"string\",\"enum\":[\"list\",\"output\",\"stop\"],\"description\":\"Default list\"},"
      "\"id\":{\"type\":\"integer\",\"minimum\":1,\"description\":\"Task id from list (output / stop)\"},"
      "\"max_chars\":{\"type\":\"integer\",\"minimum\":500,\"maximum\":100000,\"description\":\"output: the last this many characters (default 8000)\"}},"
      "\"required\":[\"chat\"],\"additionalProperties\":false}",
      tool_tasks, 0 },
};

ADE_MCP_TOOLS(chats_admin, TOOLS, 0, nullptr)

// ---- shared -----------------------------------------------------------------------------------------------

namespace {
struct Target {
    char project[20], id[32], ref[ADE_REF_CAP];
    AgentSession* s;            // null: not open
    bool self;                  // the caller's own chat
};
}  // namespace

// [UI] The chat named by the `chat` argument. False (error set) when unknown.
static bool find_target(AdeReq* r, const AdeCaller* c, Target* t) {
    *t = {};
    i32 open;
    if (!ade_find_chat(r, ade_str(r, "chat"), t->project, t->id, &open)) return false;
    ade_chat_ref(t->project, t->id, t->ref, sizeof(t->ref));
    t->s = open >= 0 ? g_sessions.open[open].s : nullptr;
    t->self = c->s && !strcmp(t->project, c->project) && !strcmp(t->id, c->id);
    return true;
}

static bool check_readable(AdeReq* r, const AdeCaller* c, const Target* t) {
    if (t->self || ade_chat_readable(c, t->project, t->id)) return true;
    return ade_errorf(r, "Not allowed: %s is another project's or the user's chat, outside your session's folders. Ask the "
                         "user (or work in full mode).", t->ref);
}

// Mode + account the chat runs with: the open session's, else its saved header's (an unknown mode counts as ask,
// as when the session is opened).
static void chat_settings(const Target* t, u8* mode, u32* account) {
    *mode = PERM_ASK;
    *account = 0;
    if (t->s) {
        sess_lock_read(t->s);
        const SessionSettings st = sess_settings(t->s);
        sess_unlock_read(t->s);
        *mode = st.mode;
        *account = st.account;
        return;
    }
    const Vec<SessionHeader>* list = prj_sessions(t->project);
    for (u32 i = 0; list && i < list->count; ++i) {
        const SessionHeader* h = &list->data[i];
        if (strcmp(h->id, t->id)) continue;
        if (!perm_mode_parse(h->mode, mode)) *mode = PERM_ASK;
        *account = h->account;
        return;
    }
}

// The caller may drive the chat as chat_send does: its folders at its mode (at least `floor`) within delegate.h's
// rule. False (error set) otherwise.
static bool check_drive(AdeReq* r, const AdeCaller* c, const Target* t, u8 floor) {
    u8 mode;
    u32 account;
    chat_settings(t, &mode, &account);
    const bool raised = mode < floor;
    if (raised) mode = floor;
    AdeScope scope;
    ade_scope_of_chat(t->project, t->id, mode, c, &scope);
    char why[256];
    if (delegate_allowed(&c->scope.d, &scope.d, why, sizeof(why))) return true;
    if (raised) return ade_errorf(r, "Not allowed: %s (restoring files counts as editing them without asking). Ask the user.", why);
    return ade_errorf(r, "Not allowed: %s. Ask the user, or lower that chat's mode first (only the user can).", why);
}

// Opens a closed chat as a background tab (as chat_send does). False (error set) when it can't.
static bool open_target(AdeReq* r, Target* t) {
    if (t->s) return true;
    t->s = state_open_session(t->project, t->id, false);
    if (!t->s) return ade_errorf(r, "Couldn't open %s (too many open tabs?).", t->ref);
    return true;
}

// The harness account (Claude Code / Codex / Antigravity) a chat's turns run on, or null for the app's own agent
// loop (a replayed harness account runs through the loop too, as in agent/loop.cpp).
static const Account* harness_of(u32 account) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, account);
    char dir[8];
    return a && a->kind == ACCT_HARNESS && !replay_dir_for(a, dir, sizeof(dir)) ? a : nullptr;
}

static const Account* harness_of_chat(const Target* t) {
    u8 mode;
    u32 account;
    chat_settings(t, &mode, &account);
    return harness_of(account);
}

// The first line of `s` (leading blank space skipped), at most max_chars characters, "…" when cut.
static void snippet(const char* s, u32 max_chars, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    if (!s) return;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') ++s;
    u32 n = 0, chars = 0;
    for (; s[n] && s[n] != '\n' && s[n] != '\r' && n + 4 < cap; ++n)
        if (((u8)s[n] & 0xC0) != 0x80 && ++chars > max_chars) break;
    while (n > 0 && ((u8)s[n] & 0xC0) == 0x80) --n;      // whole UTF-8 sequences only
    memcpy(out, s, n);
    out[n] = 0;
    if (s[n] && n + 4 <= cap) memcpy(out + n, "\xE2\x80\xA6", 4);
}

// Copies at most cap-1 bytes of s, never cutting inside a UTF-8 sequence.
static void copy_utf8(char* out, u32 cap, const char* s) {
    if (!cap) return;
    u32 n = (u32)strnlen(s, cap);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((u8)s[n] & 0xC0) == 0x80) --n;
    }
    memcpy(out, s, n);
    out[n] = 0;
}

static u32 arg_id(const AdeReq* r) {
    const i64 v = ade_int(r, "id", 0);
    return v > 0 && v <= 0xFFFFFFFFll ? (u32)v : 0;
}

static void run_tool(const JsonDoc* a, u32 o, McpToolResult* out, void (*fn)(AdeReq*)) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, fn);
    ade_finish(&r, out);
}

// ---- chat_delete ------------------------------------------------------------------------------------------

static void delete_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    Target t;
    if (!find_target(r, &c, &t)) return;
    if (t.self) {
        ade_errorf(r, "That is your own chat: only the user can delete it.");
        return;
    }
    if (!ade_spawned_by(t.project, t.id, &c) && c.scope.d.mode != PERM_FULL) {
        ade_errorf(r, "Not allowed: deleting %s can't be undone and you didn't start it (agents may delete only chats they "
                      "started, or any chat in full mode). Archive it instead (chat_update archived=true), or ask the user.", t.ref);
        return;
    }
    if (t.s && sess_busy(t.s)) {
        ade_errorf(r, "%s is running: stop it first (chat_stop), then delete it.", t.ref);
        return;
    }
    const bool chat = chats_is(t.project), keep = ade_bool(r, "keep_scratch", false);
    bool scratch_failed = false;
    if (!prj_delete_session(t.project, t.id, chat && !keep, &scratch_failed)) {
        ade_errorf(r, "Couldn't delete %s's session file.", t.ref);
        return;
    }
    ade_printf(r, "Deleted %s with its transcript and checkpoints%s.", t.ref,
               !chat ? " (files in the project aren't changed)" : keep ? " (its scratch folder kept)" : " and its scratch folder");
    if (scratch_failed) ade_printf(r, " Some files in its scratch folder couldn't be deleted (in use?).");
}

static void tool_delete(void*, const JsonDoc* a, u32 o, McpToolResult* out) { run_tool(a, o, out, delete_ui); }

// ---- chat_rewind ------------------------------------------------------------------------------------------

namespace {
constexpr u32 REWIND_LIST = 10;         // recent prompts the preview lists
constexpr u32 REWIND_FILES_SHOWN = 50;
constexpr u32 REWIND_TEXT_MAX = 4000;   // the removed prompt's text in the result
}  // namespace

// Every file a rewind would restore (NUL-separated absolute paths) lies inside the caller's folders, or full mode.
// The chat may have touched files outside its project (approved by the user there). False (error set) otherwise.
static bool files_reachable(AdeReq* r, const AdeCaller* c, const Target* t, const Vec<char>* files) {
    if (c->scope.d.mode == PERM_FULL) return true;
    for (u32 i = 0; i < files->count;) {
        const char* p = files->data + i;
        const u32 len = (u32)strnlen(p, files->count - i);
        if (len && (path_is_network_form(p) || !ade_in_caller_folders(c, t->project, t->id, p)))
            return ade_errorf(r, "Not allowed: the rewind would restore %.300s, outside your session's folders (only full mode "
                                 "restores files anywhere). Ask the user.", p);
        i += len + 1;
    }
    return true;
}

static void rewind_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    Target t;
    if (!find_target(r, &c, &t)) return;
    if (t.self) {
        ade_errorf(r, "That is your own chat: ask the user to rewind it (Rewind to here\xE2\x80\xA6 on a message, or /rewind).");
        return;
    }
    if (!check_readable(r, &c, &t)) return;
    const bool preview = ade_bool(r, "preview", false);
    if (!preview && !check_drive(r, &c, &t, PERM_PLAN)) return;
    const i64 want = ade_int(r, "message", 1);
    const u32 nth = want < 1 ? 1 : want > 1000000 ? 1000000 : (u32)want;
    if (!open_target(r, &t)) return;
    if (sess_busy(t.s)) {
        ade_errorf(r, "%s is running: stop it first (chat_stop) or wait for it (chat_wait).", t.ref);
        return;
    }

    u32 keep = ~0u, count = 0, prompts = 0;
    Vec<char> text = {}, recent = {};
    sess_lock_read(t.s);
    const Transcript* tr = sess_transcript(t.s);
    count = tr->msgs.count;
    for (u32 m = count; m-- > 0;) {
        if (!sui_is_prompt_msg(tr, m)) continue;
        ++prompts;
        if (prompts == nth) {
            keep = m;
            sui_msg_text(tr, m, &text);
        }
        if (preview && prompts <= REWIND_LIST) {
            Vec<char> one = {};
            sui_msg_text(tr, m, &one);
            char line[400];
            snippet(one.data, 100, line, sizeof(line));
            buf_printf(&recent, "  %u%s: \"%s\" (%u message%s from it on)\n", prompts, prompts == nth ? " <-" : "",
                       line[0] ? line : "(attachment)", count - m, count - m == 1 ? "" : "s");
            vec_free(&one);
        }
    }
    sess_unlock_read(t.s);
    if (keep == ~0u) {
        if (!prompts) ade_errorf(r, "%s has no prompts to rewind to.", t.ref);
        else ade_errorf(r, "%s has %u prompt%s: `message` counts back from the newest (1 = the last).", t.ref, prompts, prompts == 1 ? "" : "s");
        vec_free(&text);
        vec_free(&recent);
        return;
    }

    Vec<char> files = {};
    const u32 nfiles = sess_rewind_preview(t.s, keep, &files);
    const Account* harness = harness_of_chat(&t);
    char first[400];
    snippet(text.data, 200, first, sizeof(first));
    if (preview) {
        ade_printf(r, "Rewinding %s to prompt %u removes %u message%s: \"%s\" and everything after it.\n", t.ref, nth,
                   count - keep, count - keep == 1 ? "" : "s", first[0] ? first : "(attachment)");
        if (nfiles) {
            ade_printf(r, "Files restored to their state before it (%u):\n", nfiles);
            u32 shown = 0;
            for (u32 i = 0; i < files.count && shown < REWIND_FILES_SHOWN; ++shown) {
                const char* p = files.data + i;
                ade_printf(r, "- %s\n", p);
                i += (u32)strnlen(p, files.count - i) + 1;
            }
            if (nfiles > shown) ade_printf(r, "- ... and %u more\n", nfiles - shown);
        } else {
            ade_printf(r, "No file edits after it to restore.\n");
        }
        ade_printf(r, "Effects of shell commands (installs, deleted or generated files) aren't undone.\n");
        if (harness)
            ade_printf(r, "%s keeps its own memory of the conversation: it may still know the removed messages.\n",
                       harness_name(harness->harness));
        ade_printf(r, "\nRecent prompts (message = number, newest first):\n");
        ade_append(r, recent.data, recent.count);
        if (prompts > REWIND_LIST) ade_printf(r, "  (%u older)\n", prompts - REWIND_LIST);
    } else if (!nfiles || (check_drive(r, &c, &t, PERM_AUTO_EDIT) && files_reachable(r, &c, &t, &files))) {
        // Restoring files edits them without asking: at auto-edit, and each one inside the caller's folders.
        Vec<char> report = {};
        if (!sess_rewind(t.s, keep, &report)) {
            ade_errorf(r, "Couldn't rewind %s (it started running again, or its checkpoints couldn't be restored).", t.ref);
        } else {
            u32 lines = 0;          // one line per restored / deleted file
            for (u32 i = 0; i < report.count; ++i)
                if (report.data[i] == '\n' || (i + 1 == report.count && report.data[i])) ++lines;
            ade_printf(r, "Rewound %s: removed %u message%s from prompt %u on; %u file%s restored.\n", t.ref, count - keep,
                       count - keep == 1 ? "" : "s", nth, lines, lines == 1 ? "" : "s");
            u32 end = 0, shown = 0;
            while (end < report.count && report.data[end] && shown < REWIND_FILES_SHOWN)
                if (report.data[end++] == '\n') ++shown;
            ade_append(r, report.data, end);
            if (end && report.data[end - 1] != '\n') ade_printf(r, "\n");
            if (lines > shown && shown == REWIND_FILES_SHOWN) ade_printf(r, "... and %u more\n", lines - shown);
            if (harness)
                ade_printf(r, "%s keeps its own memory of the conversation: it may still know the removed messages.\n",
                           harness_name(harness->harness));
            const u32 len = text.count && !text.data[text.count - 1] ? text.count - 1 : text.count;
            if (len) {
                u32 n = len < REWIND_TEXT_MAX ? len : REWIND_TEXT_MAX;
                while (n < len && n > 0 && ((u8)text.data[n] & 0xC0) == 0x80) --n;
                ade_printf(r, "The removed prompt was (chat_send it again if wanted):\n");
                ade_append(r, text.data, n);
                if (n < len) ade_printf(r, "\xE2\x80\xA6");
            }
        }
        vec_free(&report);
    }
    vec_free(&files);
    vec_free(&text);
    vec_free(&recent);
}

static void tool_rewind(void*, const JsonDoc* a, u32 o, McpToolResult* out) { run_tool(a, o, out, rewind_ui); }

// ---- chat_retry -------------------------------------------------------------------------------------------

static void retry_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    Target t;
    if (!find_target(r, &c, &t)) return;
    if (t.self) {
        ade_errorf(r, "That is your own chat.");
        return;
    }
    if (!check_drive(r, &c, &t, PERM_PLAN)) return;
    if (!t.s) {
        ade_errorf(r, "%s isn't open: only a turn that just ended with an error can run again. Send the message again with "
                      "chat_send instead.", t.ref);
        return;
    }
    if (const Account* h = harness_of_chat(&t)) {
        ade_errorf(r, "%s runs on %s, which can't run a failed turn again: send the message again (chat_send).", t.ref,
                   harness_name(h->harness));
        return;
    }
    if (sess_busy(t.s)) {
        ade_errorf(r, "%s is running.", t.ref);
        return;
    }
    sess_lock_read(t.s);
    const u8 state = sess_status(t.s)->state;
    const u32 account = sess_settings(t.s).account;
    sess_unlock_read(t.s);
    if (state != SS_ERROR) {
        ade_errorf(r, "Nothing to retry: %s's last turn didn't end with an error.", t.ref);
        return;
    }
    TurnContext ctx;
    if (!state_turn_context(t.project, t.id, account, &ctx)) {
        ade_errorf(r, "Can't retry %s: its account or project folder is missing.", t.ref);
        return;
    }
    if (!sess_retry(t.s, &ctx)) {
        ade_errorf(r, "Couldn't retry %s: nothing to retry, or its account has no key or sign-in.", t.ref);
        return;
    }
    ade_printf(r, "Running %s's failed turn again (chat_wait collects its reply).", t.ref);
}

static void tool_retry(void*, const JsonDoc* a, u32 o, McpToolResult* out) { run_tool(a, o, out, retry_ui); }

// ---- chat_compact -----------------------------------------------------------------------------------------

static void compact_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    Target t;
    if (!find_target(r, &c, &t)) return;
    if (t.self) {
        ade_errorf(r, "That is your own chat: the user can compact it (/compact).");
        return;
    }
    if (!check_drive(r, &c, &t, PERM_PLAN)) return;
    if (const Account* h = harness_of_chat(&t)) {
        ade_errorf(r, "%s runs on %s, which manages its own context: compaction isn't available for it.", t.ref,
                   harness_name(h->harness));
        return;
    }
    if (!open_target(r, &t)) return;
    const bool busy = sess_busy(t.s);
    sess_lock_read(t.s);
    const u32 msgs = sess_transcript(t.s)->msgs.count;
    const u32 account = sess_settings(t.s).account;
    sess_unlock_read(t.s);
    if (!busy && msgs < 2) {
        ade_errorf(r, "Nothing to compact yet in %s.", t.ref);
        return;
    }
    char focus[2048];
    copy_utf8(focus, sizeof(focus), ade_str(r, "focus"));
    TurnContext ctx;
    if (!state_turn_context(t.project, t.id, account, &ctx)) {
        ade_errorf(r, "Can't compact %s: its account or project folder is missing.", t.ref);
        return;
    }
    if (!sess_compact(t.s, focus, &ctx)) {
        ade_errorf(r, "Couldn't compact %s: its account has no key or sign-in.", t.ref);
        return;
    }
    if (busy) ade_printf(r, "Queued: %s's conversation is summarized after its current turn.", t.ref);
    else ade_printf(r, "Summarizing %s's conversation (chat_wait waits for it).", t.ref);
}

static void tool_compact(void*, const JsonDoc* a, u32 o, McpToolResult* out) { run_tool(a, o, out, compact_ui); }

// ---- chat_queue -------------------------------------------------------------------------------------------

static void queue_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    Target t;
    if (!find_target(r, &c, &t)) return;
    if (!check_readable(r, &c, &t)) return;
    const char* action = ade_str(r, "action");
    const bool list = !action[0] || !strcmp(action, "list"), remove = !strcmp(action, "remove"), now = !strcmp(action, "send_now");
    if (!list && !remove && !now) {
        ade_errorf(r, "Unknown action \"%s\": list, remove or send_now.", action);
        return;
    }
    if (list) {
        if (!t.s) {
            ade_printf(r, "Nothing queued: %s isn't open.", t.ref);
            return;
        }
        u32 n = 0;
        sess_lock_read(t.s);
        QueuedMsg q;
        for (u32 i = 0; sess_queued(t.s, i, &q); ++i) {
            if (!n++) ade_printf(r, "Queued in %s (they run in this order after its current turn):\n", t.ref);
            char line[400];
            snippet(q.text, 200, line, sizeof(line));
            if (q.compact) ade_printf(r, "- id %u: compaction%s%s\n", q.id, line[0] ? ", focus: " : "", line);
            else ade_printf(r, "- id %u: \"%s\"", q.id, line);
            if (!q.compact && q.att_count) ade_printf(r, " (+%u attachment%s)", q.att_count, q.att_count == 1 ? "" : "s");
            if (!q.compact) ade_printf(r, "\n");
        }
        sess_unlock_read(t.s);
        if (!n) ade_printf(r, "Nothing queued in %s.", t.ref);
        return;
    }
    if (t.self) {
        ade_errorf(r, "Your own chat's queue holds the user's messages: leave it to the user.");
        return;
    }
    if (!check_drive(r, &c, &t, PERM_PLAN)) return;
    const u32 id = arg_id(r);
    if (!id) {
        ade_errorf(r, "Give the queued item's `id` (action=list shows them).");
        return;
    }
    if (!t.s) {
        ade_errorf(r, "%s isn't open: nothing is queued.", t.ref);
        return;
    }
    if (remove ? !sess_unqueue(t.s, id) : !sess_send_now(t.s, id)) {
        ade_errorf(r, "%s has no queued item %u (it started already or is gone; action=list shows them).", t.ref, id);
        return;
    }
    if (remove) ade_printf(r, "Removed queued item %u from %s.", id, t.ref);
    else ade_printf(r, "Item %u of %s runs now: its current turn was stopped (the rest of the queue follows).", id, t.ref);
}

static void tool_queue(void*, const JsonDoc* a, u32 o, McpToolResult* out) { run_tool(a, o, out, queue_ui); }

// ---- chat_tasks -------------------------------------------------------------------------------------------

// "running, 1 min 5 s", "exit 0 after 3 s", "stopped after 40 s".
static void task_status(const BgJobInfo* j, char* out, u32 cap) {
    char dur[48];
    const u64 now = tr_now_ms(), end = j->end_ms ? j->end_ms : now;
    bg_fmt_duration(end > j->start_ms && j->start_ms ? end - j->start_ms : 0, dur, sizeof(dur));
    if (j->state == BGJ_RUNNING) snprintf(out, cap, "running, %s", dur);
    else if (j->state == BGJ_KILLED) snprintf(out, cap, "stopped after %s", dur);
    else snprintf(out, cap, "exit %d after %s", j->exit_code, dur);
}

static void tasks_list(AdeReq* r, const Target* t) {
    BgJobInfo rows[BGJOB_MAX];
    const u32 n = sess_bg_list(t->s, rows, BGJOB_MAX, nullptr);
    if (!n) {
        const Account* h = harness_of_chat(t);
        if (h) ade_printf(r, "No background tasks here: %s runs its background shells itself (ask it with chat_send).", harness_name(h->harness));
        else ade_printf(r, "%s has no background tasks.", t->ref);
        return;
    }
    ade_printf(r, "Background tasks of %s (running first):\n", t->ref);
    for (u32 i = 0; i < n && i < BGJOB_MAX; ++i) {
        const BgJobInfo* j = &rows[i];
        char status[96], desc[200], cmd[300];
        task_status(j, status, sizeof(status));
        snippet(j->description, 120, desc, sizeof(desc));
        snippet(j->command, 160, cmd, sizeof(cmd));
        ade_printf(r, "- id %u [%s] %s%s%s (%llu bytes of output)%s\n", j->id, status, desc, desc[0] ? ": " : "", cmd,
                   (unsigned long long)j->out_bytes, j->by_user ? " (stopped by the user)" : "");
    }
}

static void tasks_output(AdeReq* r, const Target* t, u32 id) {
    BgJobInfo info;
    Vec<char> command = {}, cwd = {}, output = {};
    if (!sess_bg_detail(t->s, id, &info, &command, &cwd, &output)) {
        ade_errorf(r, "%s has no background task %u (action=list shows them).", t->ref, id);
    } else {
        i64 max = ade_int(r, "max_chars", 8000);
        max = max < 500 ? 500 : max > 100000 ? 100000 : max;
        char status[96];
        task_status(&info, status, sizeof(status));
        auto len_of = [](const Vec<char>* v) { return v->count && !v->data[v->count - 1] ? v->count - 1 : v->count; };
        const u32 cmd_len = len_of(&command), cwd_len = len_of(&cwd), out_len = len_of(&output);
        ade_printf(r, "Task %u of %s [%s]%s\n", id, t->ref, status, info.by_user ? " (stopped by the user)" : "");
        if (info.description[0]) ade_printf(r, "Description: %s\n", info.description);
        ade_printf(r, "Command: ");
        ade_append(r, command.data, cmd_len < 4000 ? cmd_len : 4000);
        if (cmd_len > 4000) ade_printf(r, "\xE2\x80\xA6");
        ade_printf(r, "\nFolder: ");
        ade_append(r, cwd.data, cwd_len < 1024 ? cwd_len : 1024);
        ade_printf(r, "\n");
        u32 from = out_len > (u32)max ? out_len - (u32)max : 0;
        while (from > 0 && from < out_len && ((u8)output.data[from] & 0xC0) == 0x80) ++from;     // whole characters
        if (from) {
            for (u32 k = from; k < out_len && k < from + 400; ++k)        // start at a line when one is near
                if (output.data[k] == '\n') {
                    from = k + 1;
                    break;
                }
            ade_printf(r, "Output (the last %u of %u bytes):\n", out_len - from, out_len);
        } else {
            ade_printf(r, "Output%s:\n", out_len ? "" : " (none yet)");
        }
        ade_append(r, output.data + from, out_len - from);
    }
    vec_free(&command);
    vec_free(&cwd);
    vec_free(&output);
}

static void tasks_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    Target t;
    if (!find_target(r, &c, &t)) return;
    if (!check_readable(r, &c, &t)) return;
    const char* action = ade_str(r, "action");
    const bool list = !action[0] || !strcmp(action, "list"), output = !strcmp(action, "output"), stop = !strcmp(action, "stop");
    if (!list && !output && !stop) {
        ade_errorf(r, "Unknown action \"%s\": list, output or stop.", action);
        return;
    }
    if (!t.s) {     // background shells live only as long as the open session
        if (list) ade_printf(r, "%s isn't open: it has no background tasks.", t.ref);
        else ade_errorf(r, "%s isn't open: it has no background tasks.", t.ref);
        return;
    }
    if (list) {
        tasks_list(r, &t);
        return;
    }
    const u32 id = arg_id(r);
    if (!id) {
        ade_errorf(r, "Give the task's `id` (action=list shows them).");
        return;
    }
    if (output) {
        tasks_output(r, &t, id);
        return;
    }
    if (!t.self && !check_drive(r, &c, &t, PERM_PLAN)) return;
    if (!sess_bg_stop(t.s, id)) {
        ade_errorf(r, "Task %u of %s isn't running (action=list shows them).", id, t.ref);
        return;
    }
    ade_printf(r, "Stopped task %u of %s (its whole process tree).", id, t.ref);
}

static void tool_tasks(void*, const JsonDoc* a, u32 o, McpToolResult* out) { run_tool(a, o, out, tasks_ui); }
