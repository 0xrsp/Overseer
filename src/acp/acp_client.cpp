// ACP client: agent process, initialize / authenticate, sessions, prompts, cancel, modes / config (see acp.h).
#include "acp/acp_internal.h"
#include "agent/glob.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr const char* CLIENT_NAME = "multi-acc-ade";
constexpr const char* CLIENT_VERSION = "0.1.0";
}  // namespace

// ---- transport ----

static bool send_fn(void* user, const JrpcOutMsg* m) {
    return proc_write(&((AcpClient*)user)->proc, m->json, m->len + 1);
}

static void on_out(void* user, const char* b, u32 n) {
    jrpc_feed(((AcpClient*)user)->conn, b, n);
}

static void on_err(void* user, const char* b, u32 n) {
    log_ring_add(&((AcpClient*)user)->log, b, n);
}

// $/cancel_request from the agent withdraws one of its own requests (a permission prompt still open here).
static void cancel_request(AcpClient* c, const JsonDoc* d, u32 params) {
    JrpcId id;
    if (!jrpc_id_from(d, json_get(d, params, "requestId"), &id)) return;
    u64 token = 0;
    AcquireSRWLockExclusive(&c->lock);
    for (u32 i = 0; i < ACP_MAX_PENDING_PERMS && !token; ++i) {
        AcpPendingPerm* p = &c->perms[i];
        if (p->used && p->id.is_string == id.is_string && !strcmp(p->id.text, id.text)) {
            token = p->token;
            p->used = false;
        }
    }
    ReleaseSRWLockExclusive(&c->lock);
    if (!token) return;
    jrpc_respond_error(c->conn, &id, JRPC_REQUEST_CANCELLED, "Request cancelled");
    if (c->ev.on_permission_cancelled) c->ev.on_permission_cancelled(c->ev.user, token);
}

static void on_notification(void* user, const char* method, const JsonDoc* d, u32 params) {
    AcpClient* c = (AcpClient*)user;
    if (!strcmp(method, "session/update")) acp_on_update(c, d, params);
    else if (!strcmp(method, "$/cancel_request")) cancel_request(c, d, params);
}

static VOID CALLBACK eof_cb(void* ctx, BOOLEAN) {
    AcpClient* c = (AcpClient*)ctx;
    char why[400] = "the agent closed its output";
    i32 code = 0;
    if (proc_wait(&c->proc, 500, &code)) snprintf(why, sizeof(why), "the agent exited (code %d)", code);
    char tail[300];
    log_ring_last_line(&c->log, tail, sizeof(tail));
    if (tail[0]) {
        const u32 n = (u32)strlen(why);
        snprintf(why + n, sizeof(why) - n, "; stderr: %s", tail);
    }
    jrpc_close(c->conn, why);
    if (!c->closing && c->ev.on_closed) c->ev.on_closed(c->ev.user, why);
}

// ---- helpers ----

static void reply_err(const JrpcReply* r, const char* what, char* err, u32 cap) {
    if (r->status == JRPC_ERROR) snprintf(err, cap, "%s: error %lld: %s", what, (long long)r->code, r->message);
    else snprintf(err, cap, "%s: %s", what, r->message);
}

static bool call(AcpClient* c, const char* method, const Vec<char>* params, u32 timeout, JrpcReply* r, char* err, u32 cap) {
    const bool ok = jrpc_call(c->conn, method, params->data, params->count, timeout, nullptr, r);
    if (!ok) reply_err(r, method, err, cap);
    return ok;
}

static bool flag(const JsonDoc* d, u32 obj, const char* key) {
    bool v = false;
    json_bool(d, json_get(d, obj, key), &v);
    return v;
}

static bool present(const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    return n != JSON_NONE && json_kind(d, n) != JSON_NULL;
}

// ---- start / close ----

static bool initialize(AcpClient* c, u32 timeout, bool terminal_auth, char* err, u32 cap) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "protocolVersion");
    jw_u64(&w, ACP_PROTOCOL_VERSION);
    jw_key(&w, "clientCapabilities");
    jw_obj_begin(&w);
    jw_key(&w, "auth");
    jw_obj_begin(&w);
    jw_key(&w, "terminal");
    jw_bool(&w, terminal_auth);
    jw_obj_end(&w);
    jw_key(&w, "fs");
    jw_obj_begin(&w);
    jw_key(&w, "readTextFile");
    jw_bool(&w, true);
    jw_key(&w, "writeTextFile");
    jw_bool(&w, true);
    jw_obj_end(&w);
    jw_key(&w, "terminal");
    jw_bool(&w, false);
    jw_key(&w, "subagents");     // RFD native subagent sessions (claude-agent-acp emits subagent_update + child stream)
    jw_obj_begin(&w);
    jw_obj_end(&w);
    jw_key(&w, "session");      // boolean config options are decoded (AcpConfigOption.current_bool)
    jw_obj_begin(&w);
    jw_key(&w, "configOptions");
    jw_obj_begin(&w);
    jw_key(&w, "boolean");
    jw_obj_begin(&w);
    jw_obj_end(&w);
    jw_obj_end(&w);
    jw_obj_end(&w);
    jw_obj_end(&w);
    jw_key(&w, "clientInfo");
    jw_obj_begin(&w);
    jw_key(&w, "name");
    jw_str(&w, CLIENT_NAME);
    jw_key(&w, "title");
    jw_str(&w, "multi-acc-ade");
    jw_key(&w, "version");
    jw_str(&w, CLIENT_VERSION);
    jw_obj_end(&w);
    jw_obj_end(&w);
    JrpcReply r;
    bool ok = call(c, "initialize", &p, timeout, &r, err, cap);
    vec_free(&p);
    if (ok) {
        const JsonDoc* d = &r.doc;
        const u32 res = r.result;
        u64 v = 0;
        AcpAgentInfo* a = &c->info;
        if (!json_u64(d, json_get(d, res, "protocolVersion"), &v) || v != ACP_PROTOCOL_VERSION) {
            snprintf(err, cap, "the agent speaks ACP version %s, this client speaks %u",
                     *json_str(d, json_get(d, res, "protocolVersion")) ? json_str(d, json_get(d, res, "protocolVersion")) : "?",
                     ACP_PROTOCOL_VERSION);
            ok = false;
        } else {
            a->protocol_version = (u32)v;
            const u32 info = json_get(d, res, "agentInfo");
            strncpy_s(a->name, acp_str(d, info, "name"), _TRUNCATE);
            strncpy_s(a->title, acp_str(d, info, "title"), _TRUNCATE);
            strncpy_s(a->version, acp_str(d, info, "version"), _TRUNCATE);
            const u32 caps = json_get(d, res, "agentCapabilities");
            a->load_session = flag(d, caps, "loadSession");
            const u32 pc = json_get(d, caps, "promptCapabilities");
            a->prompt_image = flag(d, pc, "image");
            a->prompt_audio = flag(d, pc, "audio");
            a->prompt_embedded = flag(d, pc, "embeddedContext");
            const u32 mc = json_get(d, caps, "mcpCapabilities");
            a->mcp_http = flag(d, mc, "http");
            a->mcp_sse = flag(d, mc, "sse");
            const u32 sc = json_get(d, caps, "sessionCapabilities");
            a->resume_session = present(d, sc, "resume");
            a->close_session = present(d, sc, "close");
            a->list_sessions = present(d, sc, "list");
            a->additional_dirs = present(d, sc, "additionalDirectories");
            a->system_prompt = present(d, sc, "systemPrompt");
            a->system_prompt_override = present(d, json_get(d, json_get(d, sc, "systemPrompt"), "mode"), "override");
            a->logout = present(d, json_get(d, caps, "auth"), "logout");
            const u32 am = json_get(d, res, "authMethods");
            for (u32 m = json_kind(d, am) == JSON_ARRAY ? d->nodes.data[am].first : JSON_NONE; m != JSON_NONE && a->auth_count < 8;
                 m = d->nodes.data[m].next) {
                if (!*acp_str(d, m, "id")) continue;
                AcpAuthMethod* x = &a->auth[a->auth_count++];
                strncpy_s(x->id, acp_str(d, m, "id"), _TRUNCATE);
                strncpy_s(x->name, acp_str(d, m, "name"), _TRUNCATE);
                strncpy_s(x->description, acp_str(d, m, "description"), _TRUNCATE);
                strncpy_s(x->type, *acp_str(d, m, "type") ? acp_str(d, m, "type") : "agent", _TRUNCATE);
                const u32 args = json_get(d, m, "args");
                for (u32 g = json_kind(d, args) == JSON_ARRAY ? d->nodes.data[args].first : JSON_NONE; g != JSON_NONE; g = d->nodes.data[g].next) {
                    strncat_s(x->args, json_str(d, g), _TRUNCATE);
                    strncat_s(x->args, "\n", _TRUNCATE);
                }
                const u32 env = json_get(d, m, "env");
                for (u32 e = json_kind(d, env) == JSON_OBJECT ? d->nodes.data[env].first : JSON_NONE; e != JSON_NONE; e = d->nodes.data[e].next) {
                    if (json_kind(d, e) != JSON_STRING) continue;
                    strncat_s(x->env, json_key(d, e), _TRUNCATE);
                    strncat_s(x->env, "=", _TRUNCATE);
                    strncat_s(x->env, json_str(d, e), _TRUNCATE);
                    strncat_s(x->env, "\n", _TRUNCATE);
                }
            }
        }
    }
    jrpc_reply_free(&r);
    return ok;
}

AcpClient* acp_start(const AcpOpts* o, char* err, u32 cap) {
    err[0] = 0;
    if (!o->cmdline || !*o->cmdline) {
        snprintf(err, cap, "no agent command line");
        return nullptr;
    }
    AcpClient* c = (AcpClient*)calloc(1, sizeof(AcpClient));
    if (!c) {
        snprintf(err, cap, "out of memory");
        return nullptr;
    }
    InitializeSRWLock(&c->lock);
    c->ev = o->events;
    c->request_timeout = o->request_timeout_ms ? o->request_timeout_ms : 120000;
    c->scratch = (AcpScratch*)calloc(1, sizeof(AcpScratch));
    if (o->root_count && o->roots) {
        c->roots = (char**)calloc(o->root_count, sizeof(char*));
        for (u32 i = 0; c->roots && i < o->root_count; ++i) {
            char norm[ACP_PATH_CAP];
            if (o->roots[i] && path_resolve("C:\\", o->roots[i], norm, sizeof(norm))) c->roots[c->root_count++] = _strdup(norm);
        }
    }
    if (o->ro_root_count && o->ro_roots) {
        c->ro_roots = (char**)calloc(o->ro_root_count, sizeof(char*));
        for (u32 i = 0; c->ro_roots && i < o->ro_root_count; ++i) {
            char norm[ACP_PATH_CAP];
            if (o->ro_roots[i] && path_resolve("C:\\", o->ro_roots[i], norm, sizeof(norm))) c->ro_roots[c->ro_root_count++] = _strdup(norm);
        }
    }
    JrpcHandlers h = {};
    h.user = c;
    h.send = send_fn;
    h.on_request = acp_on_request;
    h.on_notification = on_notification;
    c->conn = jrpc_open(&h);
    bool ok = c->conn && c->scratch && log_ring_init(&c->log);
    if (!ok) snprintf(err, cap, "out of memory");
    if (ok) {
        ProcOpts po = {};
        po.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
        po.cmdline = o->cmdline;
        po.cwd = o->cwd;
        po.env = o->env;
        po.env_count = o->env_count;
        po.path_prepend = o->path_prepend;
        po.flags = PROC_STDIN_PIPE | PROC_STDERR_SEPARATE | PROC_NO_CAPTURE;
        po.on_out = on_out;
        po.on_err = on_err;
        po.user = c;
        po.reader_stack = 1024 * 1024;     // fs/* handlers and the UI's update callbacks run on the reader
        ok = proc_spawn(&c->proc, &po, err, cap);
    }
    if (ok) {
        HANDLE wait = nullptr;
        ok = RegisterWaitForSingleObject(&wait, c->proc.out.thread, eof_cb, c, INFINITE, WT_EXECUTEONLYONCE) != 0;
        c->eof_wait = wait;
        if (!ok) snprintf(err, cap, "can't watch the agent process");
    }
    if (ok) ok = initialize(c, o->start_timeout_ms ? o->start_timeout_ms : 60000, o->terminal_auth, err, cap);
    if (!ok) {
        acp_close(c);
        return nullptr;
    }
    return c;
}

void acp_close(AcpClient* c) {
    if (!c) return;
    InterlockedExchange(&c->closing, 1);
    proc_close_stdin(&c->proc);
    if (c->proc.process) proc_wait(&c->proc, 1500, nullptr);
    proc_kill(&c->proc);
    if (c->eof_wait) UnregisterWaitEx(c->eof_wait, INVALID_HANDLE_VALUE);
    proc_close(&c->proc);       // joins the reader threads: no callbacks after this
    jrpc_free(c->conn);
    log_ring_free(&c->log);
    if (c->scratch) {
        vec_free(&c->scratch->raw_in);
        vec_free(&c->scratch->raw_out);
        free(c->scratch);
    }
    for (u32 i = 0; i < c->root_count; ++i) free(c->roots[i]);
    free(c->roots);
    for (u32 i = 0; i < c->ro_root_count; ++i) free(c->ro_roots[i]);
    free(c->ro_roots);
    free(c);
}

const AcpAgentInfo* acp_agent_info(const AcpClient* c) {
    return &c->info;
}

bool acp_alive(AcpClient* c) {
    return !jrpc_closed(c->conn);
}

void acp_stderr(AcpClient* c, Vec<char>* out) {
    log_ring_copy(&c->log, out);
}

bool acp_runs_any(AcpClient* c, const char* const* exe_names, u32 n) {
    return proc_job_runs_any(&c->proc, exe_names, n);
}

bool acp_authenticate(AcpClient* c, const char* method_id, char* err, u32 cap) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "methodId");
    jw_str(&w, method_id);
    jw_obj_end(&w);
    JrpcReply r;
    const bool ok = call(c, "authenticate", &p, 0, &r, err, cap);     // interactive logins take as long as they take
    jrpc_reply_free(&r);
    vec_free(&p);
    return ok;
}

// ---- sessions ----

void acp_register_session(AcpClient* c, const char* id, const AcpSessionParams* p) {
    AcquireSRWLockExclusive(&c->lock);
    AcpSessionRoots* s = nullptr;
    for (u32 i = 0; i < ACP_MAX_SESSIONS && !s; ++i)
        if (c->sessions[i].used && !strcmp(c->sessions[i].id, id)) s = &c->sessions[i];
    for (u32 i = 0; i < ACP_MAX_SESSIONS && !s; ++i)
        if (!c->sessions[i].used) s = &c->sessions[i];
    if (!s) s = &c->sessions[0];    // full: the oldest slot goes
    *s = {};
    s->used = true;
    strncpy_s(s->id, id, _TRUNCATE);
    if (!p->cwd || !path_resolve("C:\\", p->cwd, s->cwd, sizeof(s->cwd))) s->used = false;     // no cwd: no fs access
    for (u32 i = 0; i < p->extra_dir_count && s->dir_count < ACP_MAX_SESSION_DIRS; ++i)
        if (p->extra_dirs[i] && path_resolve("C:\\", p->extra_dirs[i], s->dirs[s->dir_count], ACP_PATH_CAP)) ++s->dir_count;
    ReleaseSRWLockExclusive(&c->lock);
}

void acp_register_child(AcpClient* c, const char* parent_id, const char* child_id, const char* cwd) {
    if (!c || !parent_id || !*parent_id || !child_id || !*child_id) return;
    AcquireSRWLockExclusive(&c->lock);
    const char* root = parent_id;
    for (u32 i = 0; i < ACP_MAX_CHILDREN; ++i)
        if (c->children[i].used && !strcmp(c->children[i].child_id, parent_id)) {
            root = c->children[i].root_id;
            break;
        }
    AcpChildSession* slot = nullptr;
    for (u32 i = 0; i < ACP_MAX_CHILDREN && !slot; ++i)
        if (c->children[i].used && !strcmp(c->children[i].child_id, child_id)) slot = &c->children[i];
    for (u32 i = 0; i < ACP_MAX_CHILDREN && !slot; ++i)
        if (!c->children[i].used) slot = &c->children[i];
    if (!slot) {
        memmove(&c->children[0], &c->children[1], (ACP_MAX_CHILDREN - 1) * sizeof(AcpChildSession));
        slot = &c->children[ACP_MAX_CHILDREN - 1];
        *slot = {};
    }
    const bool fresh = !slot->used;
    slot->used = true;
    strncpy_s(slot->child_id, child_id, _TRUNCATE);
    if (fresh) strncpy_s(slot->root_id, root, _TRUNCATE);
    if (cwd && *cwd) {
        char norm[ACP_PATH_CAP];
        if (path_resolve("C:\\", cwd, norm, sizeof(norm))) strncpy_s(slot->cwd, norm, _TRUNCATE);
    }
    ReleaseSRWLockExclusive(&c->lock);
}

static void write_kv_list(JsonWriter* w, const char* key, const char* const* items, u32 n, char sep) {
    jw_key(w, key);
    jw_arr_begin(w);
    for (u32 i = 0; i < n; ++i) {
        const char* s = items[i] ? strchr(items[i], sep) : nullptr;
        if (!s) continue;
        jw_obj_begin(w);
        jw_key(w, "name");
        jw_str_n(w, items[i], (u32)(s - items[i]));
        jw_key(w, "value");
        ++s;
        while (sep == ':' && *s == ' ') ++s;
        jw_str(w, s);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

// Common session/new / load params. False when something requested isn't supported by the agent.
static bool session_params(AcpClient* c, const AcpSessionParams* p, const char* load_id, Vec<char>* out, char* err, u32 cap) {
    JsonWriter w;
    jw_init(&w, out);
    jw_obj_begin(&w);
    if (load_id) {
        jw_key(&w, "sessionId");
        jw_str(&w, load_id);
    }
    jw_key(&w, "cwd");
    jw_str(&w, p->cwd ? p->cwd : "");
    jw_key(&w, "mcpServers");
    jw_arr_begin(&w);
    for (u32 i = 0; i < p->mcp_count; ++i) {
        const AcpMcpServer* m = &p->mcp[i];
        if (m->http && !c->info.mcp_http) {
            snprintf(err, cap, "the agent doesn't support HTTP MCP servers (%s)", m->name);
            return false;
        }
        jw_obj_begin(&w);
        if (m->http) {
            jw_key(&w, "type");
            jw_str(&w, "http");
        }
        jw_key(&w, "name");
        jw_str(&w, m->name);
        if (m->http) {
            jw_key(&w, "url");
            jw_str(&w, m->url);
            write_kv_list(&w, "headers", m->headers, m->header_count, ':');
        } else {
            jw_key(&w, "command");
            jw_str(&w, m->command);
            jw_key(&w, "args");
            jw_arr_begin(&w);
            for (u32 a = 0; a < m->arg_count; ++a) jw_str(&w, m->args[a]);
            jw_arr_end(&w);
            write_kv_list(&w, "env", m->env, m->env_count, '=');
        }
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    if (p->extra_dir_count && c->info.additional_dirs) {
        jw_key(&w, "additionalDirectories");
        jw_arr_begin(&w);
        for (u32 i = 0; i < p->extra_dir_count; ++i) jw_str(&w, p->extra_dirs[i]);
        jw_arr_end(&w);
    }
    if (p->system_prompt && *p->system_prompt && c->info.system_prompt) {
        jw_key(&w, "systemPrompt");
        jw_obj_begin(&w);
        jw_key(&w, "mode");
        jw_str(&w, "append");
        jw_key(&w, "content");
        jw_arr_begin(&w);
        jw_obj_begin(&w);
        jw_key(&w, "type");
        jw_str(&w, "text");
        jw_key(&w, "text");
        jw_str(&w, p->system_prompt);
        jw_obj_end(&w);
        jw_arr_end(&w);
        jw_obj_end(&w);
    }
    if (p->meta_json && *p->meta_json) {
        jw_key(&w, "_meta");
        if (!jrpc_write_json(&w, p->meta_json, (u32)strlen(p->meta_json), JSON_OBJECT)) {
            snprintf(err, cap, "session _meta must be a JSON object");
            return false;
        }
    }
    jw_obj_end(&w);
    return true;
}

static void session_result(const JsonDoc* d, u32 res, AcpSessionInfo* out) {
    out->has_modes = acp_decode_modes(d, json_get(d, res, "modes"), &out->modes);
    out->has_config = acp_decode_config(d, json_get(d, res, "configOptions"), &out->config);
    out->has_models = acp_decode_models(d, json_get(d, res, "models"), &out->models);
}

bool acp_session_new(AcpClient* c, const AcpSessionParams* p, AcpSessionInfo* out, char* err, u32 cap) {
    memset(out, 0, sizeof(*out));
    Vec<char> params = {};
    if (!session_params(c, p, nullptr, &params, err, cap)) {
        vec_free(&params);
        return false;
    }
    JrpcReply r;
    bool ok = call(c, "session/new", &params, c->request_timeout, &r, err, cap);
    vec_free(&params);
    if (ok) {
        const char* sid = acp_str(&r.doc, r.result, "sessionId");
        if (!*sid || strlen(sid) >= sizeof(out->session_id)) {
            snprintf(err, cap, "session/new: no valid sessionId in the answer");
            ok = false;
        } else {
            strncpy_s(out->session_id, sid, _TRUNCATE);
            session_result(&r.doc, r.result, out);
            acp_register_session(c, sid, p);
        }
    }
    jrpc_reply_free(&r);
    return ok;
}

bool acp_session_load(AcpClient* c, const char* session_id, const AcpSessionParams* p, AcpSessionInfo* out, char* err, u32 cap) {
    memset(out, 0, sizeof(*out));
    if (!c->info.load_session) {
        snprintf(err, cap, "the agent can't load sessions");
        return false;
    }
    Vec<char> params = {};
    if (!session_params(c, p, session_id, &params, err, cap)) {
        vec_free(&params);
        return false;
    }
    acp_register_session(c, session_id, p);     // replayed tool calls may already read files
    JrpcReply r;
    const bool ok = call(c, "session/load", &params, 0, &r, err, cap);     // replay length is unbounded
    vec_free(&params);
    if (ok) {
        strncpy_s(out->session_id, session_id, _TRUNCATE);
        session_result(&r.doc, r.result, out);
    }
    jrpc_reply_free(&r);
    return ok;
}

// ---- prompts ----

static void write_block(JsonWriter* w, const AcpBlock* b) {
    jw_obj_begin(w);
    jw_key(w, "type");
    switch (b->type) {
        case ACP_IMAGE:
        case ACP_AUDIO:
            jw_str(w, b->type == ACP_IMAGE ? "image" : "audio");
            jw_key(w, "data");
            jw_str(w, b->data_b64 ? b->data_b64 : "");
            jw_key(w, "mimeType");
            jw_str(w, b->mime ? b->mime : (b->type == ACP_IMAGE ? "image/png" : "audio/wav"));
            if (b->uri) {
                jw_key(w, "uri");
                jw_str(w, b->uri);
            }
            break;
        case ACP_RESOURCE_LINK:
            jw_str(w, "resource_link");
            jw_key(w, "uri");
            jw_str(w, b->uri ? b->uri : "");
            jw_key(w, "name");
            jw_str(w, b->name ? b->name : (b->uri ? b->uri : ""));
            if (b->mime) {
                jw_key(w, "mimeType");
                jw_str(w, b->mime);
            }
            break;
        case ACP_RESOURCE:
            jw_str(w, "resource");
            jw_key(w, "resource");
            jw_obj_begin(w);
            jw_key(w, "uri");
            jw_str(w, b->uri ? b->uri : "");
            if (b->mime) {
                jw_key(w, "mimeType");
                jw_str(w, b->mime);
            }
            jw_key(w, b->text || !b->data_b64 ? "text" : "blob");
            jw_str(w, b->text ? b->text : b->data_b64 ? b->data_b64 : "");
            jw_obj_end(w);
            break;
        default:
            jw_str(w, "text");
            jw_key(w, "text");
            jw_str(w, b->text ? b->text : "");
            break;
    }
    jw_obj_end(w);
}

namespace {
struct PromptCb {
    AcpPromptDone fn;
    AcpPromptDoneEx fn_ex;
    void* user;
};
}  // namespace

static u8 stop_from(const char* s) {
    if (!strcmp(s, "end_turn")) return ACP_STOP_END_TURN;
    if (!strcmp(s, "max_tokens")) return ACP_STOP_MAX_TOKENS;
    if (!strcmp(s, "max_turn_requests")) return ACP_STOP_MAX_TURN_REQUESTS;
    if (!strcmp(s, "refusal")) return ACP_STOP_REFUSAL;
    if (!strcmp(s, "cancelled")) return ACP_STOP_CANCELLED;
    return ACP_STOP_END_TURN;   // unknown future reasons still end the turn
}

static void prompt_done(void* user, JrpcReply* r) {
    PromptCb cb = *(PromptCb*)user;
    free(user);
    AcpTurnUsage usage = {};
    u8 stop = ACP_STOP_ERROR;
    char msg[600] = "";
    if (r->status == JRPC_OK) {
        stop = stop_from(acp_str(&r->doc, r->result, "stopReason"));
        acp_decode_turn_usage(&r->doc, r->result, &usage);
    } else {
        reply_err(r, "session/prompt", msg, sizeof(msg));
    }
    if (cb.fn_ex) cb.fn_ex(cb.user, stop, msg, &usage);
    else cb.fn(cb.user, stop, msg);
}

static bool prompt_send(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, AcpPromptDone fn, AcpPromptDoneEx fn_ex,
                        void* user, char* err, u32 cap);

bool acp_prompt_async(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, AcpPromptDone fn, void* user,
                      char* err, u32 cap) {
    return prompt_send(c, session_id, blocks, n, fn, nullptr, user, err, cap);
}

bool acp_prompt_async_ex(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, AcpPromptDoneEx fn, void* user,
                         char* err, u32 cap) {
    return prompt_send(c, session_id, blocks, n, nullptr, fn, user, err, cap);
}

static bool prompt_send(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, AcpPromptDone fn, AcpPromptDoneEx fn_ex,
                        void* user, char* err, u32 cap) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "sessionId");
    jw_str(&w, session_id);
    jw_key(&w, "prompt");
    jw_arr_begin(&w);
    for (u32 i = 0; i < n; ++i) write_block(&w, &blocks[i]);
    jw_arr_end(&w);
    jw_obj_end(&w);
    PromptCb* cb = (PromptCb*)malloc(sizeof(PromptCb));
    if (!cb || !p.data) {
        free(cb);
        vec_free(&p);
        snprintf(err, cap, "out of memory");
        return false;
    }
    cb->fn = fn;
    cb->fn_ex = fn_ex;
    cb->user = user;
    // No timeout: a turn runs as long as the agent works; acp_cancel ends it.
    jrpc_request(c->conn, "session/prompt", p.data, p.count, 0, prompt_done, cb);
    vec_free(&p);
    return true;    // prompt_done has run already (with the error) when the send failed
}

namespace {
struct PromptWait {
    HANDLE ev;
    u8 stop;
    char error[600];
};
void prompt_wait_fn(void* user, u8 stop, const char* error) {
    PromptWait* w = (PromptWait*)user;
    w->stop = stop;
    strncpy_s(w->error, error ? error : "", _TRUNCATE);
    SetEvent(w->ev);
}
}  // namespace

bool acp_prompt(AcpClient* c, const char* session_id, const AcpBlock* blocks, u32 n, u8* stop, char* err, u32 cap) {
    PromptWait w = {};
    w.ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!w.ev || !acp_prompt_async(c, session_id, blocks, n, prompt_wait_fn, &w, err, cap)) {
        if (w.ev) CloseHandle(w.ev);
        *stop = ACP_STOP_ERROR;
        return false;
    }
    WaitForSingleObject(w.ev, INFINITE);
    CloseHandle(w.ev);
    *stop = w.stop;
    if (w.stop == ACP_STOP_ERROR) snprintf(err, cap, "%s", w.error);
    return w.stop != ACP_STOP_ERROR;
}

void acp_cancel(AcpClient* c, const char* session_id) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "sessionId");
    jw_str(&w, session_id);
    jw_obj_end(&w);
    jrpc_notify(c->conn, "session/cancel", p.data, p.count);
    vec_free(&p);
    // The spec: every pending permission request of the turn is answered "cancelled".
    AcpPendingPerm gone[ACP_MAX_PENDING_PERMS];
    u32 n = 0;
    AcquireSRWLockExclusive(&c->lock);
    for (u32 i = 0; i < ACP_MAX_PENDING_PERMS; ++i) {
        if (c->perms[i].used && !strcmp(c->perms[i].session_id, session_id)) {
            gone[n++] = c->perms[i];
            c->perms[i].used = false;
        }
    }
    ReleaseSRWLockExclusive(&c->lock);
    for (u32 i = 0; i < n; ++i) {
        static const char k_cancelled[] = "{\"outcome\":{\"outcome\":\"cancelled\"}}";
        jrpc_respond(c->conn, &gone[i].id, k_cancelled, (u32)sizeof(k_cancelled) - 1);
        if (c->ev.on_permission_cancelled) c->ev.on_permission_cancelled(c->ev.user, gone[i].token);
    }
}

void acp_permission_respond(AcpClient* c, u64 token, const char* option_id) {
    AcpPendingPerm p = {};
    AcquireSRWLockExclusive(&c->lock);
    for (u32 i = 0; i < ACP_MAX_PENDING_PERMS && !p.used; ++i) {
        if (c->perms[i].used && c->perms[i].token == token) {
            p = c->perms[i];
            c->perms[i].used = false;
        }
    }
    ReleaseSRWLockExclusive(&c->lock);
    if (!p.used) return;
    Vec<char> o = {};
    JsonWriter w;
    jw_init(&w, &o);
    jw_obj_begin(&w);
    jw_key(&w, "outcome");
    jw_obj_begin(&w);
    jw_key(&w, "outcome");
    jw_str(&w, option_id ? "selected" : "cancelled");
    if (option_id) {
        jw_key(&w, "optionId");
        jw_str(&w, option_id);
    }
    jw_obj_end(&w);
    jw_obj_end(&w);
    jrpc_respond(c->conn, &p.id, o.data, o.count);
    vec_free(&o);
}

// ---- modes / config / models ----

static bool simple(AcpClient* c, const char* method, const char* session_id, const char* key, const char* value, char* err, u32 cap) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "sessionId");
    jw_str(&w, session_id);
    jw_key(&w, key);
    jw_str(&w, value);
    jw_obj_end(&w);
    JrpcReply r;
    const bool ok = call(c, method, &p, c->request_timeout, &r, err, cap);
    jrpc_reply_free(&r);
    vec_free(&p);
    return ok;
}

bool acp_session_set_title(AcpClient* c, const char* session_id, const char* title, char* err, u32 cap) {
    return simple(c, "session/set_title", session_id, "title", title, err, cap);
}

bool acp_session_delete(AcpClient* c, const char* session_id, char* err, u32 cap) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "sessionId");
    jw_str(&w, session_id);
    jw_obj_end(&w);
    JrpcReply r;
    const bool ok = call(c, "session/delete", &p, c->request_timeout, &r, err, cap);
    jrpc_reply_free(&r);
    vec_free(&p);
    return ok;
}

bool acp_set_mode(AcpClient* c, const char* session_id, const char* mode_id, char* err, u32 cap) {
    return simple(c, "session/set_mode", session_id, "modeId", mode_id, err, cap);
}

bool acp_set_model(AcpClient* c, const char* session_id, const char* model_id, char* err, u32 cap) {
    return simple(c, "session/set_model", session_id, "modelId", model_id, err, cap);
}

static bool set_config(AcpClient* c, const char* session_id, const char* config_id, const char* value, const bool* bval,
                       AcpConfig* out, char* err, u32 cap) {
    Vec<char> p = {};
    JsonWriter w;
    jw_init(&w, &p);
    jw_obj_begin(&w);
    jw_key(&w, "sessionId");
    jw_str(&w, session_id);
    jw_key(&w, "configId");
    jw_str(&w, config_id);
    if (bval) {
        jw_key(&w, "type");
        jw_str(&w, "boolean");
        jw_key(&w, "value");
        jw_bool(&w, *bval);
    } else {
        jw_key(&w, "value");
        jw_str(&w, value);
    }
    jw_obj_end(&w);
    JrpcReply r;
    const bool ok = call(c, "session/set_config_option", &p, c->request_timeout, &r, err, cap);
    if (ok && out) acp_decode_config(&r.doc, json_get(&r.doc, r.result, "configOptions"), out);
    jrpc_reply_free(&r);
    vec_free(&p);
    return ok;
}

bool acp_set_config(AcpClient* c, const char* session_id, const char* config_id, const char* value, AcpConfig* out, char* err, u32 cap) {
    return set_config(c, session_id, config_id, value, nullptr, out, err, cap);
}

bool acp_set_config_bool(AcpClient* c, const char* session_id, const char* config_id, bool value, AcpConfig* out, char* err, u32 cap) {
    return set_config(c, session_id, config_id, nullptr, &value, out, err, cap);
}
