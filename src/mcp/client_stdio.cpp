// MCP stdio transport: the server is a child process in a kill-on-close job; JSON-RPC lines over its stdin / stdout,
// stderr kept in a bounded ring (see client.h).
#include "mcp/client_internal.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

void mcp_log_add(McpLog* l, const char* s, u32 n) {
    if (!l->buf) return;
    AcquireSRWLockExclusive((SRWLOCK*)&l->lock);
    if (n >= MCP_LOG_CAP) {
        memcpy(l->buf, s + n - MCP_LOG_CAP, MCP_LOG_CAP);
        l->pos = 0;
        l->len = MCP_LOG_CAP;
    } else {
        for (u32 i = 0; i < n;) {
            const u32 at = (l->pos + l->len) % MCP_LOG_CAP;
            const u32 room = MCP_LOG_CAP - at;
            const u32 k = n - i < room ? n - i : room;
            memcpy(l->buf + at, s + i, k);
            i += k;
            const u32 grown = l->len + k;
            if (grown > MCP_LOG_CAP) {
                l->pos = (l->pos + grown - MCP_LOG_CAP) % MCP_LOG_CAP;
                l->len = MCP_LOG_CAP;
            } else {
                l->len = grown;
            }
        }
    }
    ReleaseSRWLockExclusive((SRWLOCK*)&l->lock);
}

void mcp_log_copy(McpLog* l, Vec<char>* out) {
    buf_append(out, "", 0);
    if (!l->buf) return;
    AcquireSRWLockShared((SRWLOCK*)&l->lock);
    u32 skip = 0;   // don't start inside a UTF-8 sequence once the ring wrapped
    if (l->len == MCP_LOG_CAP)
        while (skip < 3 && skip < l->len && ((u8)l->buf[(l->pos + skip) % MCP_LOG_CAP] & 0xC0) == 0x80) ++skip;
    for (u32 i = skip; i < l->len;) {
        const u32 at = (l->pos + i) % MCP_LOG_CAP;
        const u32 k = MCP_LOG_CAP - at < l->len - i ? MCP_LOG_CAP - at : l->len - i;
        buf_append(out, l->buf + at, k);
        i += k;
    }
    ReleaseSRWLockShared((SRWLOCK*)&l->lock);
}

static bool stdio_send(void* user, const JrpcOutMsg* m) {
    McpClient* c = (McpClient*)user;
    return proc_write(&c->proc, m->json, m->len + 1);
}

static void stdio_abandon(void* user, u64 id, bool timed_out) {
    McpClient* c = (McpClient*)user;
    char p[160];
    const int n = snprintf(p, sizeof(p), "{\"requestId\":%llu,\"reason\":\"%s\"}", (unsigned long long)id,
                           timed_out ? "timed out" : "cancelled by the user");
    if (n > 0 && (u32)n < sizeof(p)) jrpc_notify(c->conn, "notifications/cancelled", p, (u32)n);
}

static void on_out(void* user, const char* bytes, u32 len) {
    jrpc_feed(((McpClient*)user)->conn, bytes, len);
}

static void on_err(void* user, const char* bytes, u32 len) {
    mcp_log_add(&((McpClient*)user)->log, bytes, len);
}

// The stdout reader thread ended: the server closed its output (usually: exited).
static VOID CALLBACK eof_cb(void* ctx, BOOLEAN) {
    McpClient* c = (McpClient*)ctx;
    char why[128] = "the server closed its output";
    i32 code = 0;
    if (proc_wait(&c->proc, 500, &code)) snprintf(why, sizeof(why), "the server exited (code %d)", code);
    mcp_client_on_transport_closed(c, why);
}

bool mcp_stdio_start(McpClient* c, const McpClientOpts* o, char* err, u32 cap) {
    c->log.buf = (char*)malloc(MCP_LOG_CAP);
    JrpcHandlers h = {};
    h.user = c;
    h.send = stdio_send;
    h.on_request = mcp_client_on_request;
    h.on_notification = mcp_client_on_notification;
    h.on_abandon = stdio_abandon;
    c->conn = jrpc_open(&h);
    if (!c->conn || !c->log.buf) {
        snprintf(err, cap, "out of memory");
        return false;
    }
    ProcOpts po = {};
    po.cmdline = o->cmdline;
    po.cwd = o->cwd;
    po.env = o->env;
    po.env_count = o->env_count;
    po.flags = PROC_STDIN_PIPE | PROC_STDERR_SEPARATE | PROC_NO_CAPTURE;
    po.on_out = on_out;
    po.on_err = on_err;
    po.user = c;
    if (!proc_spawn(&c->proc, &po, err, cap)) return false;
    HANDLE wait = nullptr;
    if (!RegisterWaitForSingleObject(&wait, c->proc.out.thread, eof_cb, c, INFINITE, WT_EXECUTEONLYONCE)) {
        snprintf(err, cap, "can't watch the server process (%lu)", GetLastError());
        return false;
    }
    c->eof_wait = wait;
    return true;
}

void mcp_stdio_shutdown(McpClient* c) {
    // Spec shutdown: close stdin, give the server a moment to exit, then end the job.
    proc_close_stdin(&c->proc);
    if (c->proc.process) proc_wait(&c->proc, 1500, nullptr);
    proc_kill(&c->proc);
    if (c->eof_wait) {
        UnregisterWaitEx(c->eof_wait, INVALID_HANDLE_VALUE);    // waits for a running eof_cb
        c->eof_wait = nullptr;
    }
    proc_close(&c->proc);
    if (c->conn) jrpc_close(c->conn, "the client closed the connection");
}
