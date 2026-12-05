// ade chat tools, part 2: chat_wait, chat_read, chat_stop, chat_update.
#include "app/ade_mcp_chats.h"
#include "agent/bgjobs.h"
#include "app/projects_panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "llm/models.h"
#include "project/chats.h"
#include "text/usage_fmt.h"
#include <stdio.h>
#include <string.h>

// ---- chat_wait --------------------------------------------------------------------------------------------

namespace {
constexpr u32 WAIT_MAX = 8;
struct WaitState {
    const char (*refs)[ADE_REF_CAP];
    u32 n;
    u32 max_chars;
    bool report;                // last round: append the report
    bool done[WAIT_MAX];
    u32 done_count;
};
}  // namespace

static void wait_ui(AdeReq* r) {
    WaitState* w = (WaitState*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    w->done_count = 0;
    for (u32 i = 0; i < w->n; ++i) {
        char project[20], id[32], state[400] = "closed";
        i32 open;
        AdeReq find = *r;           // its own text: the error replaces only that
        find.text = {};
        const bool found = ade_find_chat(&find, w->refs[i], project, id, &open);
        if (!found) {               // unknown: counts as done, reported with the reason
            w->done[i] = true;
            ++w->done_count;
            if (w->report) {
                ade_printf(r, "## %s\n", w->refs[i]);
                ade_append(r, find.text.data, find.text.count);
                ade_printf(r, "\n\n");
            }
        }
        vec_free(&find.text);
        if (!found) continue;
        if (c.s && !strcmp(project, c.project) && !strcmp(id, c.id)) {
            w->done[i] = true;
            ++w->done_count;
            if (w->report) ade_printf(r, "## %s/%s\nThat is your own chat.\n\n", project, id);
            continue;
        }
        AgentSession* s = open >= 0 ? g_sessions.open[open].s : nullptr;
        bool done = true;
        if (s) ade_chat_state(s, state, sizeof(state), &done, ade_chat_readable(&c, project, id));
        w->done[i] = done;
        w->done_count += done;
        if (!w->report) continue;
        ade_printf(r, "## %s/%s: %s\n", project, id, state);
        if (!ade_chat_readable(&c, project, id)) {
            ade_printf(r, "(its messages are outside your session's reach: another project's or the user's chat)\n\n");
            continue;
        }
        if (!s) {
            ade_printf(r, "(not open: chat_read shows its messages)\n\n");
            continue;
        }
        Vec<char> reply = {};
        sess_lock_read(s);
        delegate_last_reply(sess_transcript(s), w->max_chars / w->n, &reply);
        sess_unlock_read(s);
        if (!done) ade_printf(r, "Its reply so far:\n");
        ade_append(r, reply.count ? reply.data : "(no reply text yet)", reply.count ? reply.count : 19);
        ade_printf(r, "\n\n");
        vec_free(&reply);
    }
}

bool ade_wait_chats(AdeReq* r, const char (*refs)[ADE_REF_CAP], u32 n, bool any, u32 timeout_s, u32 max_chars) {
    if (n > WAIT_MAX) n = WAIT_MAX;
    if (timeout_s < 1) timeout_s = 1;
    if (timeout_s > 600) timeout_s = 600;
    if (max_chars < 500) max_chars = 500;
    WaitState w = {};
    w.refs = refs;
    w.n = n;
    w.max_chars = max_chars;
    void* saved = r->data;
    r->data = &w;
    const f64 t0 = timer_now();
    bool finished = false, interrupted = false;
    const u32 keep = r->text.count;     // e.g. chat_new's "Started chat" line
    for (;;) {
        if (!ade_run(r, wait_ui)) break;
        finished = any ? w.done_count > 0 : w.done_count == w.n;
        if (finished || timer_now() - t0 >= timeout_s) break;
        if (!ade_sleep(r, 300)) {
            interrupted = true;
            break;
        }
    }
    if (!r->error) {
        r->text.count = keep;
        w.report = true;
        if (!finished && !interrupted) ade_printf(r, "Still running after %u s (call chat_wait again to keep waiting).\n\n", timeout_s);
        if (interrupted) ade_printf(r, "Stopped waiting.\n\n");
        ade_run(r, wait_ui);
    }
    r->data = saved;
    return finished;
}

void ade_tool_chat_wait(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    char refs[WAIT_MAX][ADE_REF_CAP];
    u32 n = 0;
    if (ade_str(&r, "chat")[0]) str_copy(refs[n++], ADE_REF_CAP, ade_str(&r, "chat"));
    const u32 arr = json_get(a, o, "chats");
    if (json_kind(a, arr) == JSON_ARRAY)
        for (u32 k = json_node(a, arr)->first; k != JSON_NONE && n < WAIT_MAX; k = json_node(a, k)->next)
            if (json_kind(a, k) == JSON_STRING) str_copy(refs[n++], ADE_REF_CAP, json_str(a, k));
    if (!n) ade_errorf(&r, "chat_wait needs `chat` or `chats`.");
    else ade_wait_chats(&r, refs, n, ade_bool(&r, "any", false), (u32)ade_int(&r, "timeout_s", 50), (u32)ade_int(&r, "max_chars", 12000));
    ade_finish(&r, out);
}

// ---- chat_read --------------------------------------------------------------------------------------------

namespace {
struct ReadState {
    char project[20], id[32];
    bool closed;                // read the file on the worker
};
}  // namespace

// The first line of s, at most max bytes (never cut inside a character), "…" when cut.
static void first_line(const char* s, u32 max, char* out, u32 cap) {
    if (max + 4 > cap) max = cap - 4;
    u32 n = 0;
    while (s[n] && s[n] != '\n' && s[n] != '\r' && n < max) ++n;
    const bool cut = s[n] && s[n] != '\n' && s[n] != '\r';
    if (cut)
        while (n && ((u8)s[n] & 0xC0) == 0x80) --n;
    memcpy(out, s, n);
    if (cut || s[n]) {
        memcpy(out + n, "\xE2\x80\xA6", 3);
        n += 3;
    }
    out[n] = 0;
}

static void duration_text(u64 ms, char* out, u32 cap) {
    const u64 s = ms / 1000;
    if (s < 60) snprintf(out, cap, "%llus", (unsigned long long)s);
    else if (s < 3600) snprintf(out, cap, "%llum %02llus", (unsigned long long)(s / 60), (unsigned long long)(s % 60));
    else snprintf(out, cap, "%lluh %02llum", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60));
}

// Context fill: the harness agent's report, else the last reply's tokens against its model's window (as the composer's
// status line). Under sess_lock_read.
static void read_context(AgentSession* s, const SessStatus* st, u64* used, u64* size) {
    *used = st->ctx_used;
    *size = st->ctx_size;
    if (*size) return;
    const Transcript* t = sess_transcript(s);
    for (u32 i = t ? t->msgs.count : 0; i-- > 0;) {
        const Msg* m = &t->msgs.data[i];
        if (m->role != ROLE_ASSISTANT || m->provider == PROV_HARNESS) continue;
        const Usage& u = m->usage;
        if (!u.input && !u.cache_read && !u.cache_write) continue;
        ModelCaps scratch;
        const ModelCaps* c = model_caps(m->provider, tr_s(t, m->model), &scratch);
        *used = u.input + u.cache_read + u.cache_write + u.output;
        *size = c ? c->context : 0;
        return;
    }
}

// chat_read's compact sections of an open chat: usage, todos, queued messages, the pending question's options,
// background shells. Each line bounded; the caller cuts the whole to its budget.
static void read_details(AgentSession* s, Vec<char>* out) {
    char line[320], a[32], b[32], c[32];
    sess_lock_read(s);
    const SessStatus* st = sess_status(s);
    u64 used, size;
    read_context(s, st, &used, &size);
    const u64 in = st->usage_total.input + st->usage_total.cache_read + st->usage_total.cache_write;
    if (in || st->usage_total.output || st->cost_micro_usd || size) {
        ufmt_tokens(in, a, sizeof(a));
        ufmt_tokens(st->usage_total.output, b, sizeof(b));
        ufmt_cost(st->cost_micro_usd, c, sizeof(c));
        buf_printf(out, "Usage: %s in / %s out tokens%s%s", a, b, c[0] ? ", cost ~" : "", c);
        if (size) {
            ufmt_tokens(used, a, sizeof(a));
            ufmt_tokens(size, b, sizeof(b));
            buf_printf(out, ", context %u%% (%s of %s)", (u32)(used * 100 / size), a, b);
        }
        buf_printf(out, "\n");
    }
    const TodoList* td = sess_todos(s);
    if (td && td->count) {
        u32 done = 0;
        for (u32 i = 0; i < td->count && i < TODO_MAX; ++i) done += td->items[i].status == TODO_COMPLETED;
        buf_printf(out, "Todos (%u/%u done):\n", done, td->count);
        for (u32 i = 0; i < td->count && i < TODO_MAX; ++i) {
            const TodoItem* t = &td->items[i];
            first_line(t->content, 200, line, sizeof(line));
            buf_printf(out, "  [%s] %s\n", t->status == TODO_COMPLETED ? "x" : t->status == TODO_IN_PROGRESS ? ">" : " ", line);
        }
    }
    QueuedMsg q;
    u32 nq = 0;
    for (u32 i = 0; sess_queued(s, i, &q); ++i) {
        if (!nq++) buf_printf(out, "Queued (run after the current turn):\n");
        if (nq > 20) continue;
        first_line(q.text ? q.text : "", 160, line, sizeof(line));
        buf_printf(out, "  #%u %s%s", q.id, q.compact ? "/compact " : "", line);
        if (q.att_count) buf_printf(out, " (+%u attachment%s)", q.att_count, q.att_count == 1 ? "" : "s");
        buf_printf(out, "\n");
    }
    if (nq > 20) buf_printf(out, "  (%u more)\n", nq - 20);
    if (const QuestionAsk* qa = sess_question(s)) {
        // The state line quotes the question's first 300 characters; a longer one follows in full here.
        const u32 qlen = (u32)strnlen(qa->question, sizeof(qa->question));
        if (qlen > 300) {
            buf_printf(out, "Question:\n");
            buf_append(out, qa->question, qlen);
            buf_printf(out, "\n");
        }
        const u32 no = qa->option_count < 8 ? qa->option_count : 8;
        if (no) {
            buf_printf(out, "Suggested answers%s:", qa->multiple ? " (several may be picked)" : "");
            for (u32 i = 0; i < no; ++i) buf_printf(out, "%s \"%.250s\"", i ? " |" : "", qa->options[i]);
            buf_printf(out, "\n");
        }
    }
    sess_unlock_read(s);
    BgJobInfo jobs[BGJOB_MAX];
    const u32 nj = sess_bg_list(s, jobs, BGJOB_MAX, nullptr);
    const u64 now = tr_now_ms();
    for (u32 i = 0; i < nj && i < BGJOB_MAX; ++i) {
        const BgJobInfo* j = &jobs[i];
        if (!i) buf_printf(out, "Background shells:\n");
        const u64 end = j->state == BGJ_RUNNING ? now : j->end_ms;
        duration_text(end > j->start_ms && j->start_ms ? end - j->start_ms : 0, a, sizeof(a));
        first_line(j->description[0] ? j->description : j->command, 160, line, sizeof(line));
        if (j->state == BGJ_RUNNING) buf_printf(out, "  #%u running for %s: %s\n", j->id, a, line);
        else if (j->state == BGJ_KILLED) buf_printf(out, "  #%u stopped after %s: %s\n", j->id, a, line);
        else buf_printf(out, "  #%u exited (code %d) after %s: %s\n", j->id, j->exit_code, a, line);
    }
}

static void read_ui(AdeReq* r) {
    ReadState* rs = (ReadState*)r->data;
    AdeCaller c;
    ade_caller(r, &c);
    i32 open;
    if (!ade_find_chat(r, ade_str(r, "chat"), rs->project, rs->id, &open)) return;
    if (!ade_chat_readable(&c, rs->project, rs->id)) {
        ade_errorf(r, "Not allowed: %s/%s is another project's or the user's chat, outside your session's folders. Ask the "
                      "user (or work in full mode).", rs->project, rs->id);
        return;
    }
    if (open < 0) {
        rs->closed = true;
        return;
    }
    AgentSession* s = g_sessions.open[open].s;
    SessionHeader h;
    ade_open_header(s, &h);
    ade_chat_line(r, &c, &h, s);
    i64 msgs = ade_int(r, "messages", 6), max = ade_int(r, "max_chars", 16000);
    msgs = msgs < 1 ? 1 : msgs > 100 ? 100 : msgs;
    max = max < 1000 ? 1000 : max > 200000 ? 200000 : max;
    if (ade_bool(r, "details", true)) {         // at most half the budget; the excerpt gets the rest
        Vec<char> det = {};
        read_details(s, &det);
        u32 n = det.count;
        if (n > (u32)max / 2) {
            n = (u32)max / 2;
            while (n && ((u8)det.data[n] & 0xC0) == 0x80) --n;
        }
        if (n) ade_append(r, det.data, n);
        if (n < det.count) ade_printf(r, "\xE2\x80\xA6 (details cut)\n");
        max -= n;
        vec_free(&det);
    }
    Vec<char> ex = {};
    sess_lock_read(s);
    delegate_excerpt(sess_transcript(s), (u32)msgs, (u32)max, &ex);
    const bool streaming = sess_live(s) != nullptr;
    sess_unlock_read(s);
    ade_printf(r, "\n");
    ade_append(r, ex.data, ex.count);
    if (streaming) ade_printf(r, "\n[a reply is being written right now]");
    vec_free(&ex);
}

void ade_tool_chat_read(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ReadState rs = {};
    r.data = &rs;
    if (ade_run(&r, read_ui) && rs.closed) {       // a saved chat: read the file here, not on the UI thread
        SessionHeader h = {};
        Transcript t = {};
        if (!session_load(rs.project, rs.id, &h, &t)) {
            ade_errorf(&r, "Couldn't read %s/%s.", rs.project, rs.id);
        } else {
            i64 msgs = ade_int(&r, "messages", 6), max = ade_int(&r, "max_chars", 16000);
            msgs = msgs < 1 ? 1 : msgs > 100 ? 100 : msgs;
            max = max < 1000 ? 1000 : max > 200000 ? 200000 : max;
            ade_printf(&r, "%s/%s \"%s\" [closed] model %s / mode %s\n\n", rs.project, rs.id, h.title, h.model[0] ? h.model : "default", h.mode);
            Vec<char> ex = {};
            delegate_excerpt(&t, (u32)msgs, (u32)max, &ex);
            ade_append(&r, ex.data, ex.count);
            vec_free(&ex);
        }
        tr_free(&t);
    }
    ade_finish(&r, out);
}

// ---- chat_stop --------------------------------------------------------------------------------------------

static void stop_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    char project[20], id[32];
    i32 open;
    if (!ade_find_chat(r, ade_str(r, "chat"), project, id, &open)) return;
    if (c.s && !strcmp(project, c.project) && !strcmp(id, c.id)) {
        ade_errorf(r, "That is your own chat: just end your turn.");
        return;
    }
    if (!ade_chat_readable(&c, project, id)) {
        ade_errorf(r, "Not allowed: %s/%s is another project's or the user's chat. Ask the user.", project, id);
        return;
    }
    if (open < 0 || !sess_busy(g_sessions.open[open].s)) {
        ade_printf(r, "%s/%s isn't running.", project, id);
        return;
    }
    sess_stop(g_sessions.open[open].s);
    ade_printf(r, "Stopped %s/%s.", project, id);
}

void ade_tool_chat_stop(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, stop_ui);
    ade_finish(&r, out);
}

// ---- chat_update ------------------------------------------------------------------------------------------

static bool closed_header(const char* project, const char* id, SessionHeader* out) {
    Vec<SessionHeader> list = {};
    session_list(project, &list);
    bool found = false;
    for (u32 i = 0; i < list.count && !found; ++i)
        if (!strcmp(list.data[i].id, id)) {
            *out = list.data[i];
            found = true;
        }
    vec_free(&list);
    return found;
}

// chat_update `project`: moves the chat (state_move_session) when the caller could give it its mode there. Updates
// `project` to the new place. False (error set) when it can't.
static bool move_chat(AdeReq* r, const AdeCaller* c, char* project, const char* id) {
    const char* to = ade_str(r, "project");
    char ref[ADE_REF_CAP];
    ade_chat_ref(project, id, ref, sizeof(ref));
    if (!chats_is(to) && !projects_find(&g_projects, to)) return ade_errorf(r, "There is no project %s (project_list shows them).", to);
    if (!strcmp(to, project)) {
        ade_printf(r, "%s is already in %s.\n", ref, state_project_name(to));
        return true;
    }
    u8 mode = PERM_ASK;
    const i32 open = sessui_find_open(project, id);
    if (open >= 0) {
        AgentSession* s = g_sessions.open[open].s;
        sess_lock_read(s);
        mode = sess_settings(s).mode;
        sess_unlock_read(s);
    } else {
        SessionHeader h;
        if (closed_header(project, id, &h) && !perm_mode_parse(h.mode, &mode)) mode = PERM_ASK;
    }
    AdeScope scope;
    ade_scope_of_chat(to, id, mode, c, &scope);
    char why[256];
    if (!delegate_allowed(&c->scope.d, &scope.d, why, sizeof(why)))
        return ade_errorf(r, "Not allowed to move %s to %s: %s. Ask the user, or lower its mode first.", ref, state_project_name(to), why);
    if (!state_move_session(project, id, to, why, sizeof(why))) return ade_errorf(r, "Couldn't move %s: %s", ref, why);
    ade_printf(r, "Moved to %s: now %s/%s; its next turn works in %s.\n", state_project_name(to), to, id,
               chats_is(to) ? "its own scratch folder" : "that project's folder");
    str_copy(project, 20, to);
    return true;
}

static void update_ui(AdeReq* r) {
    AdeCaller c;
    ade_caller(r, &c);
    char project[20], id[32], ref[ADE_REF_CAP];
    i32 open;
    if (!ade_find_chat(r, ade_str(r, "chat"), project, id, &open)) return;
    ade_chat_ref(project, id, ref, sizeof(ref));
    const bool self = c.s && !strcmp(project, c.project) && !strcmp(id, c.id);
    if (!self && !ade_chat_readable(&c, project, id)) {
        ade_errorf(r, "Not allowed: %s is another project's or the user's chat. Ask the user.", ref);
        return;
    }
    const bool settings = ade_has(r, "account") || ade_has(r, "model") || ade_has(r, "effort") || ade_has(r, "mode");
    if (ade_has(r, "open") && !ade_bool(r, "open", true) && self) {
        ade_errorf(r, "You can't close your own chat.");
        return;
    }
    if (settings && self) {
        ade_errorf(r, "Your own chat's account / model / mode are the user's to change.");
        return;
    }
    if (ade_has(r, "project") && self) {
        ade_errorf(r, "You can't move your own chat while you run in it: ask the user to drag it to the other project.");
        return;
    }
    if (settings || ade_bool(r, "open", false)) {
        if (open < 0) {
            if (!state_open_session(project, id, false)) {
                ade_errorf(r, "Couldn't open %s (too many open tabs?).", ref);
                return;
            }
            open = sessui_find_open(project, id);
            ade_printf(r, "Opened %s as a tab.\n", ref);
        } else if (g_sessions.open[open].background) {
            state_show_tab(open);
            ade_printf(r, "Gave %s its tab back.\n", ref);
        }
    }
    AgentSession* s = open >= 0 ? g_sessions.open[open].s : nullptr;
    if (settings) {
        sess_lock_read(s);
        SessionSettings st = sess_settings(s);
        sess_unlock_read(s);
        if (ade_has(r, "account")) {
            const Account* a = ade_find_account(r, ade_str(r, "account"));
            if (!a) return;
            if (a->id != st.account) {
                st.account = a->id;
                st.model[0] = 0;
                st.effort = EFF_DEFAULT;
            }
        }
        if (ade_has(r, "model")) {
            if (!ade_check_model(r, st.account, ade_str(r, "model"))) return;
            str_copy(st.model, sizeof(st.model), ade_str(r, "model"));
        }
        if (ade_has(r, "effort") && !ade_parse_effort(r, ade_str(r, "effort"), &st.effort)) return;
        state_settings_resolve(&st);
        if (ade_has(r, "mode") && !perm_mode_parse(ade_str(r, "mode"), &st.mode)) {
            ade_errorf(r, "Unknown mode \"%s\".", ade_str(r, "mode"));
            return;
        }
        AdeScope scope;
        ade_scope_of_chat(project, id, st.mode, &c, &scope);
        char why[256];
        if (!delegate_allowed(&c.scope.d, &scope.d, why, sizeof(why))) {
            ade_errorf(r, "Not allowed: %s. Ask the user to change it.", why);
            return;
        }
        sess_set_settings(s, &st);
        const Account* a = acct_find((const AcctTable*)&g_accounts, st.account);
        ade_printf(r, "%s now runs on %s / %s / %s / mode %s (from its next turn).\n", ref, a ? a->label : "?",
                   st.model[0] ? st.model : "default model", effort_id(st.effort), perm_mode_name(st.mode));
    }
    if (ade_has(r, "title")) {
        if (s) sess_set_title(s, ade_str(r, "title"));
        else session_set_title(project, id, ade_str(r, "title"));
        ade_printf(r, "Renamed to \"%s\".\n", ade_str(r, "title"));
    }
    if (ade_has(r, "pinned") || ade_has(r, "archived")) {
        u8 flags = 0;
        if (s) {
            sess_lock_read(s);
            flags = sess_header(s)->flags;
            sess_unlock_read(s);
        } else {
            SessionHeader h;
            if (closed_header(project, id, &h)) flags = h.flags;
        }
        const u8 old = flags;
        if (ade_has(r, "pinned")) flags = ade_bool(r, "pinned", false) ? (u8)(flags | SESSION_PINNED) : (u8)(flags & ~SESSION_PINNED);
        if (ade_has(r, "archived")) flags = ade_bool(r, "archived", false) ? (u8)(flags | SESSION_ARCHIVED) : (u8)(flags & ~SESSION_ARCHIVED);
        if (s) sess_set_flags(s, flags);
        else session_set_flags(project, id, flags);
        ade_printf(r, "%s%s.\n", flags & SESSION_PINNED ? "Pinned" : "Not pinned", flags & SESSION_ARCHIVED ? ", archived" : "");
        // Archiving closes the tab, as in the panel (not the caller's own: the user may be watching it).
        const bool archiving = (flags & SESSION_ARCHIVED) && !(old & SESSION_ARCHIVED);
        if (archiving && open >= 0 && !g_sessions.open[open].background && !self && !ade_has(r, "open")) {
            const bool running = state_close_tab(open);
            ade_printf(r, "Closed its tab%s.\n", running ? " (its running turn goes on in the background)" : "");
        }
    }
    if (ade_has(r, "project")) {
        if (!move_chat(r, &c, project, id)) return;
        open = sessui_find_open(project, id);
    }
    if (ade_has(r, "open") && !ade_bool(r, "open", true)) {
        if (open < 0 || g_sessions.open[open].background) {
            ade_printf(r, "%s has no tab.\n", ref);
        } else {
            const bool running = state_close_tab(open);
            ade_printf(r, "Closed its tab%s.\n", running ? " (its running turn goes on in the background)" : "");
        }
    }
    prj_sessions_invalidate(nullptr);
    if (!r->text.count) ade_printf(r, "Nothing to change.");
}

void ade_tool_chat_update(void*, const JsonDoc* a, u32 o, McpToolResult* out) {
    AdeReq r;
    ade_begin(&r, a, o);
    ade_run(&r, update_ui);
    ade_finish(&r, out);
}
