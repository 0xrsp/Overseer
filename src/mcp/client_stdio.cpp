// MCP stdio transport: the server is a child process in a kill-on-close job; JSON-RPC lines over its stdin / stdout,
// stderr kept in a bounded ring (see client.h).
#include "mcp/client_internal.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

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
    log_ring_add(&((McpClient*)user)->log, bytes, len);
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
    log_ring_init(&c->log);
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
    po.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    po.cmdline = o->cmdline;
    po.cwd = o->cwd;
    po.env = o->env;
    po.env_count = o->env_count;
    po.flags = PROC_STDIN_PIPE | PROC_STDERR_SEPARATE | PROC_NO_CAPTURE;
    po.on_out = on_out;
    po.on_err = on_err;
    po.user = c;
    po.reader_stack = 256 * 1024;   // JSON-RPC dispatch and event callbacks run on the reader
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
