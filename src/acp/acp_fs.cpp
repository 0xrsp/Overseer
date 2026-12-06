// Agent → client requests: session/request_permission (answered later by the UI), fs/read_text_file and
// fs/write_text_file inside the session's roots; anything else is "method not found" (see acp.h).
#include "acp/acp_internal.h"
#include "agent/fsutil.h"
#include "agent/glob.h"
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 FS_MAX_BYTES = 10u * 1024 * 1024;
constexpr i32 ERR_RESOURCE_NOT_FOUND = -32002;     // ACP's resource_not_found
}  // namespace

static u8 perm_kind(const char* k) {
    if (!strcmp(k, "allow_once")) return ACP_ALLOW_ONCE;
    if (!strcmp(k, "allow_always")) return ACP_ALLOW_ALWAYS;
    if (!strcmp(k, "reject_once")) return ACP_REJECT_ONCE;
    if (!strcmp(k, "reject_always")) return ACP_REJECT_ALWAYS;
    return ACP_PERM_OTHER;
}

static void respond_cancelled(JrpcConn* conn, const JrpcId* id) {
    static const char k_cancelled[] = "{\"outcome\":{\"outcome\":\"cancelled\"}}";
    jrpc_respond(conn, id, k_cancelled, (u32)sizeof(k_cancelled) - 1);
}

static void request_permission(AcpClient* c, JrpcConn* conn, const JrpcId* id, const JsonDoc* d, u32 params) {
    AcpPermissionRequest req = {};
    req.session_id = acp_str(d, params, "sessionId");
    if (!acp_decode_tool_call(c, d, json_get(d, params, "toolCall"), true, &req.tool)) {
        req.tool = {};
        req.tool.id = req.tool.title = req.tool.name = "";
    }
    const u32 opts = json_get(d, params, "options");
    for (u32 o = json_kind(d, opts) == JSON_ARRAY ? d->nodes.data[opts].first : JSON_NONE; o != JSON_NONE && req.option_count < ACP_MAX_PERM_OPTIONS;
         o = d->nodes.data[o].next) {
        if (!*acp_str(d, o, "optionId")) continue;
        AcpPermOption* po = &req.options[req.option_count++];
        strncpy_s(po->id, acp_str(d, o, "optionId"), _TRUNCATE);
        strncpy_s(po->name, acp_str(d, o, "name"), _TRUNCATE);
        po->kind = perm_kind(acp_str(d, o, "kind"));
    }
    AcpPendingPerm* slot = nullptr;
    AcquireSRWLockExclusive(&c->lock);
    for (u32 i = 0; i < ACP_MAX_PENDING_PERMS && !slot; ++i)
        if (!c->perms[i].used) slot = &c->perms[i];
    if (slot && c->ev.on_permission && req.option_count) {
        slot->used = true;
        slot->token = ++c->next_token;
        slot->id = *id;
        strncpy_s(slot->session_id, req.session_id, _TRUNCATE);
        req.token = slot->token;
    } else {
        slot = nullptr;
    }
    ReleaseSRWLockExclusive(&c->lock);
    if (!slot) {        // no UI, nothing to choose or too many open: the turn goes on without this tool
        respond_cancelled(conn, id);
        return;
    }
    c->ev.on_permission(c->ev.user, &req);
}

// Resolves `path` against the session's cwd and checks it is inside its roots (cwd, additional dirs, client roots,
// and for read-only calls `ro_roots`).
static bool session_path(AcpClient* c, const char* session_id, const char* path, bool allow_ro, char* out, u32 cap, char* err, u32 ecap) {
    bool ok = false;
    AcquireSRWLockShared(&c->lock);
    const AcpSessionRoots* s = nullptr;
    const char* base_cwd = nullptr;
    for (u32 i = 0; i < ACP_MAX_SESSIONS && !s; ++i)
        if (c->sessions[i].used && !strcmp(c->sessions[i].id, session_id)) s = &c->sessions[i];
    if (!s) {
        for (u32 i = 0; i < ACP_MAX_CHILDREN && !s; ++i) {
            if (!c->children[i].used || strcmp(c->children[i].child_id, session_id)) continue;
            for (u32 j = 0; j < ACP_MAX_SESSIONS && !s; ++j)
                if (c->sessions[j].used && !strcmp(c->sessions[j].id, c->children[i].root_id)) s = &c->sessions[j];
            if (s && c->children[i].cwd[0]) base_cwd = c->children[i].cwd;
        }
    }
    if (!s) {
        snprintf(err, ecap, "unknown session");
    } else {
        // Only resolve relative paths against a child's reported cwd if it lies inside the root session's folders.
        const char* cwd = s->cwd;
        if (base_cwd) {
            bool base_ok = path_inside(base_cwd, s->cwd);
            for (u32 i = 0; i < s->dir_count && !base_ok; ++i) base_ok = path_inside(base_cwd, s->dirs[i]);
            for (u32 i = 0; i < c->root_count && !base_ok; ++i) base_ok = path_inside(base_cwd, c->roots[i]);
            if (base_ok) cwd = base_cwd;
        }
        if (!*path || !path_resolve(cwd, path, out, cap)) {
            snprintf(err, ecap, "invalid path");
        } else {
            ok = path_inside(out, s->cwd);
            for (u32 i = 0; i < s->dir_count && !ok; ++i) ok = path_inside(out, s->dirs[i]);
            for (u32 i = 0; i < c->root_count && !ok; ++i) ok = path_inside(out, c->roots[i]);
            if (allow_ro)
                for (u32 i = 0; i < c->ro_root_count && !ok; ++i) ok = path_inside(out, c->ro_roots[i]);
            if (!ok) snprintf(err, ecap, "access denied: %.200s is outside the session's folders", out);
        }
    }
    ReleaseSRWLockShared(&c->lock);
    return ok;
}

static void read_text_file(AcpClient* c, JrpcConn* conn, const JrpcId* id, const JsonDoc* d, u32 params) {
    char path[ACP_PATH_CAP], err[512];
    if (!session_path(c, acp_str(d, params, "sessionId"), acp_str(d, params, "path"), true, path, sizeof(path), err, sizeof(err))) {
        jrpc_respond_error(conn, id, JRPC_INVALID_PARAMS, err);
        return;
    }
    Vec<char> raw = {}, text = {};
    if (!fs_read(path, &raw, FS_MAX_BYTES, err, sizeof(err))) {
        FsStat st;
        const bool missing = !fs_stat(path, &st) || !st.exists;
        jrpc_respond_error(conn, id, missing ? ERR_RESOURCE_NOT_FOUND : JRPC_INTERNAL_ERROR, missing ? "Resource not found" : err);
        vec_free(&raw);
        return;
    }
    TextFormat fmt;
    if (text_is_binary(raw.data, raw.count) || !text_decode(raw.data, raw.count, &text, &fmt)) {
        jrpc_respond_error(conn, id, JRPC_INVALID_PARAMS, "not a text file");
        vec_free(&raw);
        vec_free(&text);
        return;
    }
    text_to_lf(&text);
    // line (1-based) / limit select a range of lines.
    u64 line = 1, limit = 0;
    json_u64(d, json_get(d, params, "line"), &line);
    json_u64(d, json_get(d, params, "limit"), &limit);
    u32 start = 0, end = text.count;
    for (u64 l = 1; l < line && start < text.count; ++l) {
        const char* nl = (const char*)memchr(text.data + start, '\n', text.count - start);
        start = nl ? (u32)(nl - text.data) + 1 : text.count;
    }
    if (limit) {
        end = start;
        for (u64 l = 0; l < limit && end < text.count; ++l) {
            const char* nl = (const char*)memchr(text.data + end, '\n', text.count - end);
            end = nl ? (u32)(nl - text.data) + 1 : text.count;
        }
    }
    Vec<char> out = {};
    JsonWriter w;
    jw_init(&w, &out);
    jw_obj_begin(&w);
    jw_key(&w, "content");
    jw_str_n(&w, text.data ? text.data + start : "", end - start);
    jw_obj_end(&w);
    jrpc_respond(conn, id, out.data, out.count);
    vec_free(&out);
    vec_free(&raw);
    vec_free(&text);
}

static void write_text_file(AcpClient* c, JrpcConn* conn, const JrpcId* id, const JsonDoc* d, u32 params) {
    char path[ACP_PATH_CAP], err[512];
    // Plan mode holds even when the agent has no plan mode of its own to switch to.
    if (c->ev.may_write && !c->ev.may_write(c->ev.user)) {
        jrpc_respond_error(conn, id, JRPC_INVALID_PARAMS, "access denied: the session is in plan mode (read-only)");
        return;
    }
    if (!session_path(c, acp_str(d, params, "sessionId"), acp_str(d, params, "path"), false, path, sizeof(path), err, sizeof(err))) {
        jrpc_respond_error(conn, id, JRPC_INVALID_PARAMS, err);
        return;
    }
    const u32 cn = json_get(d, params, "content");
    if (json_kind(d, cn) != JSON_STRING || d->nodes.data[cn].len > FS_MAX_BYTES) {
        jrpc_respond_error(conn, id, JRPC_INVALID_PARAMS, json_kind(d, cn) != JSON_STRING ? "content must be a string" : "content too large");
        return;
    }
    // An existing file keeps its encoding and line endings.
    TextFormat fmt = { ENC_UTF8, false };
    Vec<char> old = {}, decoded = {}, bytes = {};
    if (fs_read(path, &old, FS_MAX_BYTES, err, sizeof(err)) && !text_is_binary(old.data, old.count))
        text_decode(old.data, old.count, &decoded, &fmt);
    text_encode(json_str(d, cn), d->nodes.data[cn].len, &fmt, &bytes);
    const bool ok = fs_write_atomic(path, bytes.data ? bytes.data : "", bytes.count, err, sizeof(err));
    if (ok) jrpc_respond(conn, id, "{}", 2);
    else jrpc_respond_error(conn, id, JRPC_INTERNAL_ERROR, err);
    vec_free(&old);
    vec_free(&decoded);
    vec_free(&bytes);
    if (ok && c->ev.on_file_written) c->ev.on_file_written(c->ev.user, path);
}

void acp_on_request(void* user, JrpcConn* conn, const JrpcId* id, const char* method, const JsonDoc* d, u32 params) {
    AcpClient* c = (AcpClient*)user;
    if (!strcmp(method, "session/request_permission")) {
        request_permission(c, conn, id, d, params);
    } else if (!strcmp(method, "fs/read_text_file")) {
        read_text_file(c, conn, id, d, params);
    } else if (!strcmp(method, "fs/write_text_file")) {
        write_text_file(c, conn, id, d, params);
    } else {
        char msg[160];
        snprintf(msg, sizeof(msg), "Method not found: %.100s", method);
        jrpc_respond_error(conn, id, JRPC_METHOD_NOT_FOUND, msg);
    }
}
