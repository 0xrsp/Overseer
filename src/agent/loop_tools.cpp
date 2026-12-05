// Tool calls of one assistant message: permissions (perm.h; asking the user when needed), running (read-only
// calls in parallel batches, `task` calls as subagents, up to TASK_PAR_MAX at once), and the results message.
//
// Read-only roots: read-only tools (read / glob / grep / list) may also read the skill folders (project/skills.h)
// without a prompt: their permission check sees the skill folders as extra roots, and an approved path outside the
// project roots sets ToolCtx.allow_outside as usual. Writing tools see only the project roots.
#include "agent/fsutil.h"
#include "agent/glob.h"
#include "agent/loop_internal.h"
#include "core/json.h"
#include "core/str.h"
#include "mcp/server.h"
#include "project/skills.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 CALLS_MAX = 128;
constexpr u32 PAR_MAX = 4;
constexpr u32 RO_ROOTS_MAX = 64;

// Read-only tools that touch session state (todos, jobs, the user): never in a parallel batch.
const char* const s_serial[] = { "ask_user", "todo_write", "shell_output", "shell_kill" };

struct Call {
    char* id;
    char* name;
    char* args;
    u32 args_len;
    bool partial;
    const ToolDef* def;
    const McpHubTool* mcp;          // an MCP tool of the session's snapshot (def null)
    McpToolResult* mres;            // its result (images go after the text result)
    bool allow_outside;
    bool done;
    ToolResult res;
    char subject[PATH_CAP];         // the permission request's path with links / short names resolved
};

const McpHubTool* find_mcp(const AgentSession* s, const char* name) {
    if (!s->mcp || !mcp_hub_is_tool(name)) return nullptr;
    for (u32 i = 0; i < s->mcp->count; ++i)
        if (!strcmp(s->mcp->tools[i].name, name)) return &s->mcp->tools[i];
    return nullptr;
}

// An MCP call on the worker (the hub blocks this thread only; a stop cancels it).
void run_mcp(AgentSession* s, Call* c) {
    c->mres = (McpToolResult*)calloc(1, sizeof(McpToolResult));
    if (!c->mres) {
        tres_error(&c->res, "Out of memory");
        return;
    }
    const McpCallCtx ctx = { loop_root(s)->token, &s->cancel };     // the ade chat tools act for the top session
    mcp_call_ctx_set(&ctx);
    const bool ok = mcp_hub_call(c->name, c->args_len ? c->args : "{}", c->args_len ? c->args_len : 2, c->mres, &s->cancel, 0);
    mcp_call_ctx_set(nullptr);
    const McpToolResult* r = c->mres;
    if (r->text.count) tres_append(&c->res, r->text.data, r->text.count);
    else if (!ok) tres_printf(&c->res, "The MCP call failed");
    c->res.is_error = r->is_error || !ok;
}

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

bool is_task(const ToolDef* d) { return d && !strcmp(d->name, "task"); }

void set_result(Call* c, bool error, const char* fmt, const char* arg = "") {
    c->res.text.count = 0;
    if (error) tres_error(&c->res, fmt, arg);
    else tres_printf(&c->res, fmt, arg);
    c->done = true;
}

void on_output(void* user, const char* bytes, u32 len) { loop_tool_output((AgentSession*)user, bytes, len); }

void make_ctx(AgentSession* s, ToolCtx* c, TodoList* todos, bool allow_outside) {
    AgentSession* r = loop_root(s);     // a subagent's writes are checkpointed in its parent's session
    *c = {};
    c->root = s->cur.root;
    c->extra_roots = s->cur.extra_roots;
    c->extra_root_count = s->cur.extra_root_count;
    c->bash_path = s->cur.bash_path;
    c->bin_dir = s->cur.bin_dir;
    c->cp = r->cp_ok ? &r->cp : nullptr;
    c->todos = todos;
    c->jobs = &s->jobs;
    c->cancel = &s->cancel;
    c->allow_outside = allow_outside;
    c->rules = s->cur.rules;
    c->rule_count = s->cur.rule_count;
    c->user = s;
    c->on_output = on_output;
}

void set_running(AgentSession* s, const char* name) {
    if (s->parent) {        // a subagent's steps show in its parent's live output tail
        char line[256];
        snprintf(line, sizeof(line), "\n\xE2\x80\xBA %s: %s", s->task_desc[0] ? s->task_desc : "subagent", name);
        loop_tool_output(s, line, (u32)strlen(line));
        return;
    }
    AcquireSRWLockExclusive(&s->lock);
    str_copy(s->status.running_tool, sizeof(s->status.running_tool), name);
    s->status.tool_output[0] = 0;
    ReleaseSRWLockExclusive(&s->lock);
    loop_wake(s, true);
}

// One call on the worker thread (todos through a private copy so the UI never sees a half-written list).
void run_one(AgentSession* s, Call* c) {
    if (c->mcp) {
        set_running(s, c->name);
        run_mcp(s, c);
        c->done = true;
        return;
    }
    set_running(s, c->def->name);
    if (is_task(c->def)) {
        subagent_run(s, c->id, c->args, c->args_len, &c->res);
        c->done = true;
        return;
    }
    TodoList* todos = (TodoList*)malloc(sizeof(TodoList));
    if (todos) {
        AcquireSRWLockShared(&s->lock);
        *todos = s->todos;
        ReleaseSRWLockShared(&s->lock);
    }
    ToolCtx ctx;
    make_ctx(s, &ctx, todos, c->allow_outside);
    const bool writes = (c->def->flags & TOOL_WRITES) != 0;
    SRWLOCK* cp_lock = &loop_root(s)->cp_lock;
    if (writes) AcquireSRWLockExclusive(cp_lock);
    tool_run(c->def, &ctx, c->args, c->args_len, &c->res);
    if (writes) ReleaseSRWLockExclusive(cp_lock);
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

DWORD WINAPI task_thread(void* p) {
    Batch* b = (Batch*)p;
    for (;;) {
        const u32 i = b->next.fetch_add(1);
        if (i >= b->count) return 0;
        Call* c = &b->calls[i];
        subagent_run(b->s, c->id, c->args, c->args_len, &c->res);
        c->done = true;
    }
}

// Runs calls[0..count) on up to `par` threads with `fn`, waiting here (and delivering coalesced wakes).
void run_parallel(AgentSession* s, Call* calls, u32 count, u32 par, LPTHREAD_START_ROUTINE fn) {
    set_running(s, calls[0].def->name);
    Batch b;
    b.s = s;
    b.calls = calls;
    b.count = count;
    b.next = 0;
    HANDLE th[PAR_MAX];
    if (par > PAR_MAX) par = PAR_MAX;
    u32 n = 0;
    for (; n < par && n < count; ++n) {
        th[n] = CreateThread(nullptr, 0, fn, &b, 0, nullptr);
        if (!th[n]) break;
    }
    if (!n) fn(&b);         // no threads: run them here
    while (n && WaitForMultipleObjects(n, th, TRUE, 16) == WAIT_TIMEOUT) loop_wake_flush(s);
    for (u32 i = 0; i < n; ++i) CloseHandle(th[i]);
}

void run_batch(AgentSession* s, Call* calls, u32 count) {
    if (count == 1) { run_one(s, calls); return; }
    run_parallel(s, calls, count, PAR_MAX, batch_thread);
}

void run_tasks(AgentSession* s, Call* calls, u32 count) {
    if (count == 1) { run_one(s, calls); return; }
    run_parallel(s, calls, count, TASK_PAR_MAX, task_thread);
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

// Rewrites the request's path as its root + where it really is under that root (links, 8.3 short names and case
// resolved), so rules and protected names match what the call touches. False when it is inside a root by name
// but links lead it out. Paths outside every root are left alone: nothing touches them before the user approves.
bool confine_request(const PermPolicy* p, PermRequest* req, char* buf, u32 cap) {
    char abs[PATH_CAP];
    if (!req->path || !p->root || !path_resolve(p->root, req->path, abs, sizeof(abs))) return true;
    const char* root = path_inside(abs, p->root) ? p->root : nullptr;
    for (u32 i = 0; !root && i < p->extra_root_count; ++i)
        if (p->extra_roots[i] && path_inside(abs, p->extra_roots[i])) root = p->extra_roots[i];
    if (!root) return true;
    if (!fs_confine(root, abs, buf, cap)) return false;
    req->path = buf;
    return true;
}

// The two policies of a batch: `full` for every tool, `ro` (skill folders as extra roots) for read-only tools.
struct Policies {
    PermPolicy full, ro;
};

// Parses the call's arguments and asks the engine. False when the arguments are unusable (then the tool's own
// error is the result).
bool decide(AgentSession* s, const Policies* pol, Call* c, JsonDoc* doc, PermRequest* req, u8* action, char* why, u32 cap) {
    json_free(doc);
    if (!c->args_len || !json_parse(doc, c->args, c->args_len) || json_kind(doc, 0) != JSON_OBJECT) {
        if (!c->args_len) {
            json_free(doc);
            json_parse(doc, "{}", 2);
        } else {
            return false;
        }
    }
    if (c->mcp) {       // MCP tools: other programs acting on our behalf (rules match the full name)
        // Our in-process servers' hints are trusted: read-only tools follow the read-only defaults, MCP_TOOL_EDITS
        // ones the file-edit defaults; everything else counts as running a program.
        const u32 h = c->mcp->hints;
        const bool ro = (h & MCP_TOOL_READONLY) != 0;
        *req = {};
        req->tool = c->name;
        req->flags = ro ? TOOL_READONLY : (h & MCP_TOOL_EDITS) ? TOOL_WRITES : TOOL_EXEC | TOOL_NETWORK;
        *action = perm_check(ro ? &pol->ro : &pol->full, req, why, cap);
        c->allow_outside = false;
        return true;
    }
    tool_perm_request(c->def, doc, 0, req);
    // A subagent's own tool calls go through this same policy, so starting one needs no approval of its own
    // (rules naming `task` still apply; plan mode lets it run read-only).
    if (is_task(c->def)) req->flags = TOOL_READONLY;
    const PermPolicy* p = (c->def->flags & TOOL_READONLY) ? &pol->ro : &pol->full;
    const bool escapes = !confine_request(p, req, c->subject, sizeof(c->subject));
    *action = perm_check(p, req, why, cap);
    c->allow_outside = escapes || outside_roots(s, req->path);
    if (escapes && *action == PA_ALLOW && p->mode != PERM_FULL) {
        *action = PA_ASK;
        snprintf(why, cap, "path leads outside the project folders through a link (junction / symlink): %s", req->path);
    }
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

void fill_ask(AgentSession* s, const Call* c, const PermRequest* req, const char* why, PermissionAsk* a) {
    *a = {};
    str_copy(a->tool, sizeof(a->tool), c->mcp ? c->name : c->def->name);
    char subject[480] = "";
    if (c->mcp) {
        snprintf(a->summary, sizeof(a->summary), "mcp: %s \xC2\xB7 %s", c->mcp->server, c->mcp->tool);
        trim_utf8(a->summary);
    } else if (req->command) {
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
    if (!c->mcp) {
        char summary[sizeof(subject) + 80];
        snprintf(summary, sizeof(summary), "%s%s%s", c->def->name, subject[0] ? ": " : "", subject);
        copy_utf8(a->summary, sizeof(a->summary), summary);
    }
    if (s->parent) {
        char w[400];
        snprintf(w, sizeof(w), "subagent \"%s\": %s", s->task_desc[0] ? s->task_desc : "task", why);
        copy_utf8(a->why, sizeof(a->why), w);
    } else {
        copy_utf8(a->why, sizeof(a->why), why);
    }
    copy_utf8(a->args_json, sizeof(a->args_json), c->args);
}

// Asks the user; true when the call may run.
bool ask_user_permission(AgentSession* s, Call* c, const PermRequest* req, const char* why) {
    PermissionAsk a;
    fill_ask(s, c, req, why, &a);
    char msg[512];
    const u8 ans = loop_ask_permission(s, &a, msg, sizeof(msg));
    if (s->cancel) return false;
    if (ans == PANS_DENY) {
        set_result(c, true, msg[0] ? "Denied by the user: %s" : "Denied by the user", msg);
        return false;
    }
    return true;        // c->allow_outside (path outside the roots) is now approved
}

// The mode the user has picked right now: read per call, so switching it mid-turn applies to the next call. A
// subagent follows its parent's (the session the user switches).
u8 current_mode(AgentSession* s) {
    AgentSession* r = loop_root(s);
    AcquireSRWLockShared(&r->lock);
    const u8 mode = r->settings.mode;
    ReleaseSRWLockShared(&r->lock);
    return mode;
}

void commit_results(AgentSession* s, Call* calls, u32 n) {
    Vec<char> report = {};      // background shells that ended meanwhile go right after the results
    if (!s->parent) bgjobs_take_report(&s->jobs, &report);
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
        for (u32 k = 0; c->mres && k < c->mres->image_count && k < MCP_RESULT_IMAGES; ++k) {
            const McpImage* img = &c->mres->images[k];
            if (!img->b64.count) continue;
            const u32 mime = tr_str(t, img->mime[0] ? img->mime : "image/png"), data = tr_str(t, img->b64.data, img->b64.count);
            Part* p = tr_add_part(t, m, PART_IMAGE);
            if (p) {
                p->text = mime;
                p->data = data;
            }
        }
    }
    if (m != ~0u) loop_add_bg_report(s, m, &report);
    s->status.running_tool[0] = 0;
    ReleaseSRWLockExclusive(&s->lock);
    vec_free(&report);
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
        c->mcp = c->name && !c->def ? find_mcp(s, c->name) : nullptr;
        if (!c->id || !c->name || !c->args) {
            set_result(c, true, "Out of memory");
            c->def = nullptr;
            c->mcp = nullptr;
        }
    }
    return n;
}

}  // namespace

void loop_tool_output(AgentSession* s, const char* bytes, u32 len) {
    s = loop_root(s);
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

void loop_scan_ro_roots(AgentSession* s) {
    s->ro_buf.count = 0;
    s->ro_roots.count = 0;
    const char* roots[RO_ROOTS_MAX];
    u32 nroots = 0;
    if (s->cur.root && s->cur.root[0]) roots[nroots++] = s->cur.root;
    for (u32 i = 0; i < s->cur.extra_root_count && nroots < RO_ROOTS_MAX; ++i) roots[nroots++] = s->cur.extra_roots[i];
    for (u32 i = 1; i < nroots; ++i) buf_append(&s->ro_buf, roots[i], (u32)strlen(roots[i]) + 1);
    if (nroots) {
        SkillList list = {};
        skills_scan(roots, nroots, &list);
        for (u32 i = 0; i < list.items.count; ++i) {
            const char* d = list.items.data[i].dir;
            if (d[0]) buf_append(&s->ro_buf, d, (u32)strlen(d) + 1);
        }
        skills_free(&list);
    }
    for (u32 off = 0; off < s->ro_buf.count && s->ro_roots.count < SKILL_MAX + RO_ROOTS_MAX;) {
        const char* p = s->ro_buf.data + off;
        vec_push(&s->ro_roots, p);
        off += (u32)strlen(p) + 1;
    }
}

bool loop_run_tools(AgentSession* s, u32 msg, bool* cut) {
    *cut = false;
    Call* calls = (Call*)calloc(CALLS_MAX, sizeof(Call));
    if (!calls) return false;
    const u32 n = gather(s, msg, calls);
    if (s->cp_ok && !s->parent) {      // a subagent's writes belong to its parent's current turn
        AcquireSRWLockExclusive(&s->cp_lock);
        cp_begin_turn(&s->cp, loop_turn_of(&s->tr, s->tr.msgs.count) + 1);
        ReleaseSRWLockExclusive(&s->cp_lock);
    }
    loop_set_state(s, SS_TOOLS);

    Policies pol = {};
    pol.full.rules = s->cur.rules;
    pol.full.rule_count = s->cur.rule_count;
    pol.full.root = s->cur.root;
    pol.full.extra_roots = s->cur.extra_roots;
    pol.full.extra_root_count = s->cur.extra_root_count;
    pol.full.cmd_shell = !s->cur.bash_path || !s->cur.bash_path[0];     // the shell tool's cmd.exe fallback
    pol.ro = pol.full;
    if (s->ro_roots.count) {
        pol.ro.extra_roots = s->ro_roots.data;
        pol.ro.extra_root_count = s->ro_roots.count;
    }

    JsonDoc doc = {};
    char why[256];
    for (u32 i = 0; i < n && !s->cancel;) {
        Call* c = &calls[i];
        if (c->done) { ++i; continue; }
        pol.full.mode = pol.ro.mode = current_mode(s);
        if (c->partial) {
            set_result(c, true, "This call was cut off by the output token limit before its arguments were complete, so "
                                "it was not run. Make smaller calls (for example write a big file in parts).");
            *cut = true;
            ++i;
            continue;
        }
        if (!c->def && !c->mcp) {
            set_result(c, true, "Unknown tool: %s", c->name);
            ++i;
            continue;
        }
        if (is_task(c->def) && s->parent) {
            set_result(c, true, "Subagents can't start subagents: do the work yourself.");
            ++i;
            continue;
        }
        PermRequest req;
        u8 action;
        if (!decide(s, &pol, c, &doc, &req, &action, why, sizeof(why))) {
            if (c->mcp) set_result(c, true, "Invalid arguments JSON for %s: expected an object", c->name);
            else run_one(s, c);     // the tool reports the bad arguments
            ++i;
            continue;
        }
        if (action == PA_ALLOW && (batchable(c) || is_task(c->def))) {
            // A run of allowed read-only calls (or of allowed task calls) runs in parallel.
            const bool task = is_task(c->def);
            u32 j = i + 1;
            for (; j < n && j - i < CALLS_MAX; ++j) {
                Call* d = &calls[j];
                PermRequest r2;
                u8 a2;
                const bool same = task ? !d->partial && is_task(d->def) : batchable(d);
                if (d->done || !same || !decide(s, &pol, d, &doc, &r2, &a2, why, sizeof(why)) || a2 != PA_ALLOW) break;
            }
            if (task) run_tasks(s, c, j - i);
            else run_batch(s, c, j - i);
            i = j;
            continue;
        }
        if (action == PA_DENY) {
            set_result(c, true, "Permission denied: %s", why);
            ++i;
            continue;
        }
        if (action == PA_ASK) {
            if (!ask_user_permission(s, c, &req, why)) { ++i; continue; }
        }
        run_one(s, c);
        ++i;
    }
    json_free(&doc);
    commit_results(s, calls, n);
    for (u32 i = 0; i < n; ++i) {
        free(calls[i].id);
        free(calls[i].name);
        free(calls[i].args);
        tool_result_free(&calls[i].res);
        if (calls[i].mres) {
            mcp_result_free(calls[i].mres);
            free(calls[i].mres);
        }
    }
    free(calls);
    return !s->cancel;
}
