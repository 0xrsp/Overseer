// Tool calls of one assistant message: permissions (perm.h; asking the user when needed), running (read-only
// calls in parallel batches), and the results message.
#include "agent/glob.h"
#include "agent/loop_internal.h"
#include "core/json.h"
#include "core/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 CALLS_MAX = 128;
constexpr u32 PAR_MAX = 4;

// Read-only tools that touch session state (todos, jobs, the user): never in a parallel batch.
const char* const s_serial[] = { "ask_user", "todo_write", "shell_output", "shell_kill" };

struct Call {
    char* id;
    char* name;
    char* args;
    u32 args_len;
    bool partial;
    const ToolDef* def;
    bool allow_outside;
    bool done;
    ToolResult res;
};

char* dup_n(const char* s, u32 n) {
    char* d = (char*)malloc((size_t)n + 1);
    if (d) {
        memcpy(d, s, n);
        d[n] = 0;
    }
    return d;
}
char* dup(const char* s) { return dup_n(s, (u32)strlen(s)); }

bool serial_only(const ToolDef* d) {
    for (const char* n : s_serial)
        if (!strcmp(d->name, n)) return true;
    return false;
}

void set_result(Call* c, bool error, const char* fmt, const char* arg = "") {
    c->res.text.count = 0;
    if (error) tres_error(&c->res, fmt, arg);
    else tres_printf(&c->res, fmt, arg);
    c->done = true;
}

void on_output(void* user, const char* bytes, u32 len) {
    AgentSession* s = (AgentSession*)user;
    AcquireSRWLockExclusive(&s->lock);
    char* buf = s->status.tool_output;
    const u32 cap = sizeof(s->status.tool_output) - 1;
    u32 have = (u32)strnlen(buf, cap);
    if (len >= cap) {
        bytes += len - cap;
        len = cap;
        have = 0;
    } else if (have + len > cap) {
        const u32 drop = have + len - cap;
        memmove(buf, buf + drop, have - drop);
        have -= drop;
    }
    memcpy(buf + have, bytes, len);
    have += len;
    buf[have] = 0;
    u32 skip = 0;               // don't start in the middle of a UTF-8 sequence
    while (skip < have && skip < 3 && ((u8)buf[skip] & 0xC0) == 0x80) ++skip;
    if (skip) memmove(buf, buf + skip, have - skip + 1);
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, false);
}

void make_ctx(AgentSession* s, ToolCtx* c, TodoList* todos, bool allow_outside) {
    *c = {};
    c->root = s->cur.root;
    c->extra_roots = s->cur.extra_roots;
    c->extra_root_count = s->cur.extra_root_count;
    c->bash_path = s->cur.bash_path;
    c->bin_dir = s->cur.bin_dir;
    c->cp = s->cp_ok ? &s->cp : nullptr;
    c->todos = todos;
    c->jobs = &s->jobs;
    c->cancel = &s->cancel;
    c->allow_outside = allow_outside;
    c->user = s;
    c->on_output = on_output;
}

void set_running(AgentSession* s, const char* name) {
    AcquireSRWLockExclusive(&s->lock);
    str_copy(s->status.running_tool, sizeof(s->status.running_tool), name);
    s->status.tool_output[0] = 0;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
}

// One call on the worker thread (todos through a private copy so the UI never sees a half-written list).
void run_one(AgentSession* s, Call* c) {
    set_running(s, c->def->name);
    TodoList* todos = (TodoList*)malloc(sizeof(TodoList));
    if (todos) {
        AcquireSRWLockShared(&s->lock);
        *todos = s->todos;
        ReleaseSRWLockShared(&s->lock);
    }
    ToolCtx ctx;
    make_ctx(s, &ctx, todos, c->allow_outside);
    const bool writes = (c->def->flags & TOOL_WRITES) != 0;
    if (writes) AcquireSRWLockExclusive(&s->cp_lock);
    tool_run(c->def, &ctx, c->args, c->args_len, &c->res);
    if (writes) ReleaseSRWLockExclusive(&s->cp_lock);
    if (todos) {
        AcquireSRWLockExclusive(&s->lock);
        if (todos->version != s->todos.version) s->todos = *todos;
        ReleaseSRWLockExclusive(&s->lock);
        free(todos);
    }
    c->done = true;
}

struct Batch {
    AgentSession* s;
    Call* calls;
    u32 count;
    std::atomic<u32> next;
};

DWORD WINAPI batch_thread(void* p) {
    Batch* b = (Batch*)p;
    for (;;) {
        const u32 i = b->next.fetch_add(1);
        if (i >= b->count) return 0;
        Call* c = &b->calls[i];
        ToolCtx ctx;
        make_ctx(b->s, &ctx, nullptr, c->allow_outside);
        ctx.jobs = nullptr;
        ctx.on_output = nullptr;
        tool_run(c->def, &ctx, c->args, c->args_len, &c->res);
        c->done = true;
    }
}

void run_batch(AgentSession* s, Call* calls, u32 count) {
    if (count == 1) { run_one(s, calls); return; }
    set_running(s, calls[0].def->name);
    Batch b;
    b.s = s;
    b.calls = calls;
    b.count = count;
    b.next = 0;
    HANDLE th[PAR_MAX];
    u32 n = 0;
    for (; n < PAR_MAX && n < count; ++n) {
        th[n] = CreateThread(nullptr, 0, batch_thread, &b, 0, nullptr);
        if (!th[n]) break;
    }
    if (!n) batch_thread(&b);       // no threads: run them here
    while (n && WaitForMultipleObjects(n, th, TRUE, 16) == WAIT_TIMEOUT) loop_wake_flush(s);
    for (u32 i = 0; i < n; ++i) CloseHandle(th[i]);
}

bool outside_roots(const AgentSession* s, const char* path) {
    if (!path || !s->cur.root || !s->cur.root[0]) return false;
    char abs[PATH_CAP];
    if (!path_resolve(s->cur.root, path, abs, sizeof(abs))) return false;     // the tool rejects it anyway
    if (path_inside(abs, s->cur.root)) return false;
    for (u32 i = 0; i < s->cur.extra_root_count; ++i)
        if (path_inside(abs, s->cur.extra_roots[i])) return false;
    return true;
}

// Parses the call's arguments and asks the engine. False when the arguments are unusable (then the tool's own
// error is the result).
bool decide(AgentSession* s, const PermPolicy* pol, Call* c, JsonDoc* doc, PermRequest* req, u8* action, char* why, u32 cap) {
    json_free(doc);
    if (!c->args_len || !json_parse(doc, c->args, c->args_len) || json_kind(doc, 0) != JSON_OBJECT) {
        if (!c->args_len) {
            json_free(doc);
            json_parse(doc, "{}", 2);
        } else {
            return false;
        }
    }
    tool_perm_request(c->def, doc, 0, req);
    *action = perm_check(pol, req, why, cap);
    c->allow_outside = outside_roots(s, req->path);
    return true;
}

bool batchable(const Call* c) { return !c->partial && c->def && (c->def->flags & TOOL_READONLY) && !serial_only(c->def); }

// Drops an incomplete UTF-8 sequence at the end of a cut string.
void trim_utf8(char* s) {
    u32 n = (u32)strlen(s), k = n;
    while (k && ((u8)s[k - 1] & 0xC0) == 0x80) --k;        // continuation bytes of the last sequence
    if (k && (u8)s[k - 1] >= 0xC0) {
        const u8 lead = (u8)s[k - 1];
        const u32 need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
        if (n - (k - 1) < need) s[k - 1] = 0;
    }
}

void copy_utf8(char* out, u32 cap, const char* s) {
    str_copy(out, cap, s);
    trim_utf8(out);
}

void fill_ask(AgentSession* s, const PermPolicy* pol, const Call* c, const PermRequest* req, const char* why, PermissionAsk* a) {
    *a = {};
    str_copy(a->tool, sizeof(a->tool), c->def->name);
    char subject[480] = "";
    if (req->command) {
        u32 n = 0;
        for (const char* p = req->command; *p && *p != '\n' && *p != '\r' && n + 8 < sizeof(subject); ++p) subject[n++] = *p;
        subject[n] = 0;
        trim_utf8(subject);
        if (req->command[n]) str_append(subject, sizeof(subject), " ...");
    } else if (req->path) {
        char abs[PATH_CAP];
        if (path_resolve(s->cur.root, req->path, abs, sizeof(abs)) && !path_relative(s->cur.root, abs, subject, sizeof(subject)))
            str_copy(subject, sizeof(subject), abs);
        else if (!subject[0]) str_copy(subject, sizeof(subject), req->path);
    }
    char summary[sizeof(subject) + 80];
    snprintf(summary, sizeof(summary), "%s%s%s", c->def->name, subject[0] ? ": " : "", subject);
    copy_utf8(a->summary, sizeof(a->summary), summary);
    copy_utf8(a->why, sizeof(a->why), why);
    PermRule rule;
    if (perm_rule_for_always(pol, req, &rule)) {
        rule.action = PA_ALLOW;
        perm_rule_print(&rule, a->always_rule, sizeof(a->always_rule));
    }
    copy_utf8(a->args_json, sizeof(a->args_json), c->args);
}

// Asks the user; true when the call may run.
bool ask_user_permission(AgentSession* s, const PermPolicy* pol, Call* c, const PermRequest* req, const char* why) {
    PermissionAsk a;
    fill_ask(s, pol, c, req, why, &a);
    char msg[512];
    const u8 ans = loop_ask_permission(s, &a, msg, sizeof(msg));
    if (s->cancel) return false;
    if (ans == PANS_DENY) {
        set_result(c, true, msg[0] ? "Denied by the user: %s" : "Denied by the user", msg);
        return false;
    }
    if (ans == PANS_ALLOW_ALWAYS && a.always_rule[0]) {
        PermRule r;
        char err[128];
        if (perm_rule_parse(a.always_rule, &r, err, sizeof(err))) vec_push(&s->always_rules, r);
        AcquireSRWLockExclusive(&s->lock);
        buf_append(&s->new_rules, a.always_rule, (u32)strlen(a.always_rule) + 1);
        ReleaseSRWLockExclusive(&s->lock);
    }
    return true;        // c->allow_outside (path outside the roots) is now approved
}

void commit_results(AgentSession* s, Call* calls, u32 n) {
    AcquireSRWLockExclusive(&s->lock);
    Transcript* t = &s->tr;
    const u32 m = tr_add_msg(t, ROLE_USER, PROV_NONE, s->cur.account.id);
    for (u32 i = 0; m != ~0u && i < n; ++i) {
        Call* c = &calls[i];
        if (!c->done) set_result(c, true, "Cancelled by the user");
        const char* text = c->res.text.count ? c->res.text.data : "(no output)";
        tr_add_tool_result(t, m, c->id, text, (u32)strlen(text), c->res.is_error);
        if (c->res.image_b64.count) {
            const u32 mime = tr_str(t, c->res.image_mime), data = tr_str(t, c->res.image_b64.data, c->res.image_b64.count);
            Part* p = tr_add_part(t, m, !strcmp(c->res.image_mime, "application/pdf") ? PART_DOCUMENT : PART_IMAGE);
            if (p) {
                p->text = mime;
                p->data = data;
            }
        }
    }
    s->status.running_tool[0] = 0;
    ReleaseSRWLockExclusive(&s->lock);
    if (m != ~0u) loop_persist(s, m);
    loop_wake(s, true);
}

u32 gather(AgentSession* s, u32 msg, Call* calls) {
    const Transcript* t = &s->tr;
    u32 n = 0;
    for (u32 i = 0; i < t->msgs.data[msg].part_count && n < CALLS_MAX; ++i) {
        const Part* p = tr_part(t, msg, i);
        if (p->kind != PART_TOOL_CALL || (p->flags & PF_SERVER_TOOL)) continue;
        Call* c = &calls[n++];
        *c = {};
        c->id = dup(tr_s(t, p->id));
        c->name = dup(tr_s(t, p->name));
        const char* a = tr_s(t, p->args);
        c->args_len = (u32)strlen(a);
        c->args = dup_n(a, c->args_len);
        c->partial = (p->flags & PF_PARTIAL) != 0;
        c->def = c->name ? tool_find(c->name) : nullptr;
        if (!c->id || !c->name || !c->args) {
            set_result(c, true, "Out of memory");
            c->def = nullptr;
        }
    }
    return n;
}

}  // namespace

bool loop_run_tools(AgentSession* s, u32 msg, bool* cut) {
    *cut = false;
    Call* calls = (Call*)calloc(CALLS_MAX, sizeof(Call));
    if (!calls) return false;
    const u32 n = gather(s, msg, calls);
    if (s->cp_ok) {
        AcquireSRWLockExclusive(&s->cp_lock);
        cp_begin_turn(&s->cp, turn_user_count(&s->tr, s->tr.msgs.count) + 1);
        ReleaseSRWLockExclusive(&s->cp_lock);
    }
    loop_set_state(s, SS_TOOLS);

    Vec<PermRule> rules = {};
    if (s->cur.rule_count) vec_append(&rules, s->cur.rules, s->cur.rule_count);
    if (s->always_rules.count) vec_append(&rules, s->always_rules.data, s->always_rules.count);
    PermPolicy pol = {};
    AcquireSRWLockShared(&s->lock);
    pol.mode = s->settings.mode;
    ReleaseSRWLockShared(&s->lock);
    pol.rules = rules.data;
    pol.rule_count = rules.count;
    pol.root = s->cur.root;
    pol.extra_roots = s->cur.extra_roots;
    pol.extra_root_count = s->cur.extra_root_count;

    JsonDoc doc = {};
    char why[256];
    for (u32 i = 0; i < n && !s->cancel;) {
        Call* c = &calls[i];
        if (c->done) { ++i; continue; }
        if (c->partial) {
            set_result(c, true, "This call was cut off by the output token limit before its arguments were complete, so "
                                "it was not run. Make smaller calls (for example write a big file in parts).");
            *cut = true;
            ++i;
            continue;
        }
        if (!c->def) {
            set_result(c, true, "Unknown tool: %s", c->name);
            ++i;
            continue;
        }
        PermRequest req;
        u8 action;
        if (!decide(s, &pol, c, &doc, &req, &action, why, sizeof(why))) {
            run_one(s, c);          // the tool reports the bad arguments
            ++i;
            continue;
        }
        if (action == PA_ALLOW && batchable(c)) {
            u32 j = i + 1;
            for (; j < n && j - i < CALLS_MAX; ++j) {
                Call* d = &calls[j];
                PermRequest r2;
                u8 a2;
                if (d->done || !batchable(d) || !decide(s, &pol, d, &doc, &r2, &a2, why, sizeof(why)) || a2 != PA_ALLOW) break;
            }
            run_batch(s, c, j - i);
            i = j;
            continue;
        }
        if (action == PA_DENY) {
            set_result(c, true, "Permission denied: %s", why);
            ++i;
            continue;
        }
        if (action == PA_ASK) {
            if (!ask_user_permission(s, &pol, c, &req, why)) { ++i; continue; }
            // A new "always" rule applies to the following calls too.
            vec_free(&rules);
            if (s->cur.rule_count) vec_append(&rules, s->cur.rules, s->cur.rule_count);
            if (s->always_rules.count) vec_append(&rules, s->always_rules.data, s->always_rules.count);
            pol.rules = rules.data;
            pol.rule_count = rules.count;
        }
        run_one(s, c);
        ++i;
    }
    json_free(&doc);
    vec_free(&rules);
    commit_results(s, calls, n);
    for (u32 i = 0; i < n; ++i) {
        free(calls[i].id);
        free(calls[i].name);
        free(calls[i].args);
        tool_result_free(&calls[i].res);
    }
    free(calls);
    return !s->cancel;
}
