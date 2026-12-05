// Shared helpers of the ade app tools (see ade_mcp_internal.h).
#include "app/ade_mcp_internal.h"
#include "agent/fsutil.h"
#include "app/cef_browser.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "zc/str.h"
#include "project/chats.h"
#include "project/paths.h"
#include "project/session_store.h"
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- call / result ----------------------------------------------------------------------------------------

void ade_begin(AdeReq* r, const JsonDoc* a, u32 o) {
    *r = {};
    r->a = a;
    r->o = o;
    const McpCallCtx c = mcp_call_ctx();
    str_copy(r->token, sizeof(r->token), c.caller);
    r->cancel = c.cancel;
}

void ade_finish(AdeReq* r, McpToolResult* out) {
    if (!r->text.count) buf_append(&r->text, "Done.", 5);
    buf_append(&r->text, "", 1);
    if (r->error) mcp_result_error(out, "%s", r->text.data);
    else mcp_result_text(out, r->text.data, r->text.count - 1);
    vec_free(&r->text);
}

static void vappend(Vec<char>* v, const char* fmt, va_list ap) {
    char buf[2048];
    const int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n > 0) buf_append(v, buf, (u32)n < sizeof(buf) ? (u32)n : (u32)sizeof(buf) - 1);
}

void ade_printf(AdeReq* r, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vappend(&r->text, fmt, ap);
    va_end(ap);
}

void ade_append(AdeReq* r, const char* s, u32 len) { buf_append(&r->text, s, len); }

bool ade_errorf(AdeReq* r, const char* fmt, ...) {
    r->text.count = 0;
    va_list ap;
    va_start(ap, fmt);
    vappend(&r->text, fmt, ap);
    va_end(ap);
    r->error = true;
    return false;
}

namespace {
struct UiCall {
    AdeReq* r;
    void (*fn)(AdeReq*);
};
}  // namespace

bool ade_run(AdeReq* r, void (*fn)(AdeReq*)) {
    if (ade_mcp_stopping()) return ade_errorf(r, "The app is shutting down.");
    UiCall c = { r, fn };
    // The UI queue never runs a call after giving up on it, so `c` / `r` on this stack stay safe.
    if (browser_run_on_ui([](void* u) { UiCall* k = (UiCall*)u; k->fn(k->r); }, &c, ADE_UI_TIMEOUT)) return !r->error;
    return ade_errorf(r, "The app did not respond (busy or shutting down). Try again.");
}

bool ade_sleep(AdeReq* r, u32 ms) {
    for (u32 t = 0; t < ms; t += 50) {
        if (ade_mcp_stopping() || (r->cancel && *r->cancel)) return false;
        Sleep(50);
    }
    return !ade_mcp_stopping() && !(r->cancel && *r->cancel);
}

// ---- arguments --------------------------------------------------------------------------------------------

const char* ade_str(const AdeReq* r, const char* key) {
    const u32 n = json_get(r->a, r->o, key);
    return json_kind(r->a, n) == JSON_STRING ? json_str(r->a, n) : "";
}

bool ade_has(const AdeReq* r, const char* key) {
    const u32 n = json_get(r->a, r->o, key);
    return n != JSON_NONE && json_kind(r->a, n) != JSON_NULL;
}

bool ade_bool(const AdeReq* r, const char* key, bool def) {
    bool v = def;
    return json_bool(r->a, json_get(r->a, r->o, key), &v) ? v : def;
}

i64 ade_int(const AdeReq* r, const char* key, i64 def) {
    const JsonNode* n = json_node(r->a, json_get(r->a, r->o, key));
    if (!n || n->kind != JSON_NUMBER || n->num != n->num || n->num > 9.0e15 || n->num < -9.0e15) return def;
    return (i64)n->num;
}

// ---- scopes / caller --------------------------------------------------------------------------------------

bool ade_scope_of(const char* project_id, u8 mode, AdeScope* out) {
    *out = {};
    out->d.mode = mode;
    if (chats_is(project_id)) {
        out->d.scratch = true;
        return true;
    }
    const Project* p = projects_find(&g_projects, project_id);
    if (!p) return false;
    for (u32 i = 0; i < p->root_count && i < PROJECT_ROOTS_MAX; ++i) {
        str_copy(out->roots[i], sizeof(out->roots[i]), p->roots[i]);
        out->ptrs[i] = out->roots[i];
    }
    out->d.roots = out->ptrs;
    out->d.root_count = p->root_count < PROJECT_ROOTS_MAX ? p->root_count : PROJECT_ROOTS_MAX;
    return true;
}

void ade_caller(const AdeReq* r, AdeCaller* out) {
    *out = {};
    out->scope.d.mode = PERM_ASK;
    if (!r->token[0]) return;
    for (u32 i = 0; i < g_sessions.count; ++i) {
        AgentSession* s = g_sessions.open[i].s;
        if (strcmp(sess_token(s), r->token)) continue;
        out->s = s;
        str_copy(out->project, sizeof(out->project), g_sessions.open[i].project);
        str_copy(out->id, sizeof(out->id), g_sessions.open[i].id);
        sess_lock_read(s);
        const u8 mode = sess_settings(s).mode;
        sess_unlock_read(s);
        if (chats_is(out->project)) {       // a chat reaches its own scratch folder
            out->scope = {};
            out->scope.d.mode = mode;
            if (chats_scratch_dir(out->id, false, out->scope.roots[0], sizeof(out->scope.roots[0]))) {
                out->scope.ptrs[0] = out->scope.roots[0];
                out->scope.d.roots = out->scope.ptrs;
                out->scope.d.root_count = 1;
            }
        } else if (!ade_scope_of(out->project, mode, &out->scope)) {
            out->scope = {};
            out->scope.d.mode = mode;
        }
        out->depth = ade_spawn_depth(out->project, out->id);
        return;
    }
}

void ade_scope_of_chat(const char* project, const char* id, u8 mode, const AdeCaller* c, AdeScope* out) {
    if (!chats_is(project)) {
        if (!ade_scope_of(project, mode, out)) {
            *out = {};
            out->d.mode = mode;
        }
        return;
    }
    *out = {};
    out->d.mode = mode;
    if (ade_spawned_by(project, id, c)) {
        out->d.scratch = true;
    } else if (chats_scratch_dir(id, false, out->roots[0], sizeof(out->roots[0]))) {
        out->ptrs[0] = out->roots[0];
        out->d.roots = out->ptrs;
        out->d.root_count = 1;
    }
}

bool ade_chat_readable(const AdeCaller* c, const char* project, const char* id) {
    if (c->scope.d.mode == PERM_FULL) return true;
    if (!c->s) return false;
    if (!strcmp(project, c->project) && (!chats_is(project) || !strcmp(id, c->id))) return true;
    if (ade_spawned_by(project, id, c)) return true;
    AdeScope t;
    ade_scope_of_chat(project, id, PERM_PLAN, c, &t);
    return delegate_covers(&c->scope.d, &t.d);
}

bool ade_in_caller_folders(const AdeCaller* c, const char* project, const char* id, const char* path) {
    char real[PATH_CAP];
    for (u32 i = 0; i < c->scope.d.root_count; ++i)
        if (path_inside(path, c->scope.d.roots[i]) && fs_confine(c->scope.d.roots[i], path, real, sizeof(real))) return true;
    char scratch[PATH_CAP];
    return chats_is(project) && ade_spawned_by(project, id, c) && chats_scratch_dir(id, false, scratch, sizeof(scratch)) &&
           path_inside(path, scratch) && fs_confine(scratch, path, real, sizeof(real));
}

bool ade_check_mode(AdeReq* r, const AdeCaller* c, AdeScope* scope, u8 want_mode, u8* out_mode, bool* lowered) {
    const u8 max = delegate_max_mode(&c->scope.d, &scope->d);
    *lowered = false;
    if (want_mode >= PERM_MODE_COUNT) {         // the default: lowered to what the caller may give
        want_mode = scope->d.mode;
        if (want_mode > max) {
            want_mode = max;
            *lowered = true;
        }
    }
    scope->d.mode = want_mode;
    char why[256];
    if (!delegate_allowed(&c->scope.d, &scope->d, why, sizeof(why)))
        return ade_errorf(r, "Not allowed: %s. Ask the user to do it, or pick a lower mode.", why);
    *out_mode = want_mode;
    return true;
}

// ---- chats ------------------------------------------------------------------------------------------------

bool ade_find_chat(AdeReq* r, const char* ref, char* project, char* id, i32* open) {
    *open = -1;
    char pj[24], sid[40];
    if (!ref[0]) return ade_errorf(r, "Give the chat as \"<project>/<session id>\" (chat_list shows them).");
    if (!delegate_parse_ref(ref, pj, sizeof(pj), sid, sizeof(sid)))
        return ade_errorf(r, "\"%s\" is not a chat reference: use \"<project>/<session id>\" from chat_list.", ref);
    char path[PATH_CAP];
    if (!pj[0]) {
        for (u32 i = 0; i < g_sessions.count && !pj[0]; ++i)
            if (!strcmp(g_sessions.open[i].id, sid)) str_copy(pj, sizeof(pj), g_sessions.open[i].project);
        if (!pj[0] && session_path(CHATS_ID, sid, path, sizeof(path)) && path_is_file(path)) str_copy(pj, sizeof(pj), CHATS_ID);
        for (u32 i = 0; i < g_projects.rows.count && !pj[0]; ++i)
            if (session_path(g_projects.rows.data[i].id, sid, path, sizeof(path)) && path_is_file(path))
                str_copy(pj, sizeof(pj), g_projects.rows.data[i].id);
        if (!pj[0]) return ade_errorf(r, "There is no chat %s (chat_list shows them).", sid);
    }
    if (!chats_is(pj) && !projects_find(&g_projects, pj)) return ade_errorf(r, "There is no project %s (project_list shows them).", pj);
    *open = sessui_find_open(pj, sid);
    if (*open < 0 && !(session_path(pj, sid, path, sizeof(path)) && path_is_file(path)))
        return ade_errorf(r, "There is no chat %s/%s (chat_list shows them).", pj, sid);
    str_copy(project, 20, pj);
    str_copy(id, 32, sid);
    return true;
}

// Without `detail` (a chat the caller may not read: ade_chat_readable) the pending question, permission summary
// and error text are left out: they quote the chat's work.
void ade_chat_state(AgentSession* s, char* out, u32 cap, bool* done, bool detail) {
    const bool busy = sess_busy(s);
    sess_lock_read(s);
    const SessStatus* st = sess_status(s);
    *done = !busy;
    switch (st->state) {
        case SS_STREAMING: snprintf(out, cap, "%s", st->compacting ? "running (summarizing the conversation)" : "running"); break;
        case SS_TOOLS: snprintf(out, cap, "running (tool: %s)", st->running_tool); break;
        case SS_PERMISSION: {
            const PermissionAsk* p = sess_permission(s);
            snprintf(out, cap, "waiting for the user to allow %s", p && detail ? p->summary : "a tool call");
            *done = true;
            break;
        }
        case SS_QUESTION: {
            const QuestionAsk* q = sess_question(s);
            snprintf(out, cap, "waiting for an answer (chat_send answers it): %.300s", q && detail ? q->question : "");
            *done = true;
            break;
        }
        case SS_RETRY_WAIT: snprintf(out, cap, "running (retrying after: %.200s)", detail ? st->error : "an error"); break;
        case SS_ERROR: snprintf(out, cap, "stopped with an error: %.300s", detail ? st->error : "(not shown)"); break;
        default: snprintf(out, cap, "%s", busy ? "running" : "idle"); break;
    }
    sess_unlock_read(s);
}

const Account* ade_find_account(AdeReq* r, const char* key) {
    const Account* hit = nullptr;
    char* end = nullptr;
    const unsigned long id = strtoul(key, &end, 10);
    if (key[0] && end && !*end) hit = acct_find((const AcctTable*)&g_accounts, (u32)id);
    for (u32 i = 0; i < g_accounts.rows.count && !hit; ++i)
        if (str_ieq(g_accounts.rows.data[i].label, key)) hit = &g_accounts.rows.data[i];
    if (!hit) {
        ade_errorf(r, "There is no account \"%s\" (settings_get lists them).", key);
        return nullptr;
    }
    if (hit->flags & AF_DISABLED) {
        ade_errorf(r, "The account \"%s\" is disabled.", hit->label);
        return nullptr;
    }
    return hit;
}

// ---- agent-started chats ----------------------------------------------------------------------------------

namespace {
struct Spawned {
    char project[20], id[32];
    char parent_project[20], parent_id[32];
    u32 depth;
};
constexpr u32 SPAWNED_MAX = 256;
}  // namespace

static Spawned s_spawned[SPAWNED_MAX];
static u32 s_spawned_count;

void ade_spawn_note(const char* project, const char* id, const AdeCaller* parent) {
    if (!project || !project[0] || !id || !id[0]) return;
    if (s_spawned_count >= SPAWNED_MAX) {
        memmove(&s_spawned[0], &s_spawned[1], (SPAWNED_MAX - 1) * sizeof(Spawned));
        s_spawned_count = SPAWNED_MAX - 1;
    }
    Spawned* e = &s_spawned[s_spawned_count++];
    *e = {};
    str_copy(e->project, sizeof(e->project), project);
    str_copy(e->id, sizeof(e->id), id);
    if (parent && parent->s && parent->id[0]) {
        str_copy(e->parent_project, sizeof(e->parent_project), parent->project);
        str_copy(e->parent_id, sizeof(e->parent_id), parent->id);
    }
    e->depth = parent ? parent->depth + 1 : 1;
}

static const Spawned* spawned(const char* project, const char* id) {
    for (u32 i = 0; i < s_spawned_count; ++i)
        if (!strcmp(s_spawned[i].project, project) && !strcmp(s_spawned[i].id, id)) return &s_spawned[i];
    return nullptr;
}

u32 ade_spawn_depth(const char* project, const char* id) {
    const Spawned* e = spawned(project, id);
    return e ? e->depth : 0;
}

bool ade_spawned_by(const char* project, const char* id, const AdeCaller* parent) {
    const Spawned* e = spawned(project, id);
    return e && parent->s && !strcmp(e->parent_project, parent->project) && !strcmp(e->parent_id, parent->id);
}

u32 ade_spawned_children(const char* project, const char* id, AdeChatRef* out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < s_spawned_count && n < cap; ++i) {
        const Spawned* e = &s_spawned[i];
        if (strcmp(e->parent_project, project) || strcmp(e->parent_id, id)) continue;
        str_copy(out[n].project, sizeof(out[n].project), e->project);
        str_copy(out[n].id, sizeof(out[n].id), e->id);
        ++n;
    }
    return n;
}

bool ade_spawned_parent(const char* project, const char* id, AdeChatRef* out) {
    const Spawned* e = spawned(project, id);
    if (!e || !e->parent_id[0]) return false;
    str_copy(out->project, sizeof(out->project), e->parent_project);
    str_copy(out->id, sizeof(out->id), e->parent_id);
    return true;
}

void ade_spawn_moved(const char* from_project, const char* id, const char* to_project) {
    for (u32 i = 0; i < s_spawned_count; ++i) {
        Spawned* e = &s_spawned[i];
        if (!strcmp(e->project, from_project) && !strcmp(e->id, id)) str_copy(e->project, sizeof(e->project), to_project);
        if (!strcmp(e->parent_project, from_project) && !strcmp(e->parent_id, id)) str_copy(e->parent_project, sizeof(e->parent_project), to_project);
    }
}

void ade_spawn_deleted(const char* project, const char* id) {
    if (!project || !id) return;
    u32 w = 0;
    for (u32 i = 0; i < s_spawned_count; ++i) {
        Spawned* e = &s_spawned[i];
        if (!strcmp(e->project, project) && !strcmp(e->id, id)) continue;
        if (!strcmp(e->parent_project, project) && !strcmp(e->parent_id, id)) {
            e->parent_project[0] = 0;
            e->parent_id[0] = 0;
        }
        if (w != i) s_spawned[w] = *e;
        ++w;
    }
    s_spawned_count = w;
}

u32 ade_spawn_running() {
    u32 n = 0;
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (spawned(g_sessions.open[i].project, g_sessions.open[i].id) && sess_busy(g_sessions.open[i].s)) ++n;
    return n;
}

void ade_ms_text(u64 unix_ms, char* out, u32 cap) {
    if (cap) out[0] = 0;
    if (!unix_ms) return;
    ULARGE_INTEGER u;
    u.QuadPart = unix_ms * 10000ull + 116444736000000000ull;
    FILETIME ft = { u.LowPart, u.HighPart }, lt;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &lt) || !FileTimeToSystemTime(&lt, &st)) return;
    snprintf(out, cap, "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
}
