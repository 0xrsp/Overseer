#pragma once
// Shared between client.cpp (protocol) and the transports client_stdio.cpp / client_http.cpp.
#include "agent/proc.h"
#include "mcp/client.h"
#include "mcp/jsonrpc.h"
#include <windows.h>

enum McpTransport : u8 { MCP_STDIO, MCP_HTTP };

// Bounded ring of the server's stderr.
constexpr u32 MCP_LOG_CAP = 64 * 1024;
struct McpLog {
    char* buf;
    u32 pos, len;
    void* lock;             // SRWLOCK storage
};
void mcp_log_add(McpLog* l, const char* s, u32 n);
void mcp_log_copy(McpLog* l, Vec<char>* out);

// x-mcp-header annotation of a tool parameter (HTTP, modern): value at `path` (property names joined by '\x1f')
// goes into "Mcp-Param-<header>".
struct McpHeaderParam {
    char tool[128];
    char path[256];
    char header[64];
};

struct McpHttp;

struct McpClient {
    u8 transport;           // McpTransport
    volatile u8 era;        // McpEra
    char version[16];
    JrpcConn* conn;
    volatile LONG refs;
    volatile LONG closing;
    void* lock;             // SRWLOCK storage: info fields, hparams
    McpClientEvents ev;
    u32 request_timeout;

    // stdio
    Proc proc;
    void* eof_wait;         // RegisterWaitForSingleObject on the stdout reader thread
    McpLog log;

    // http
    McpHttp* http;
    Vec<McpHeaderParam> hparams;

    // info
    char server_name[128];
    char server_version[64];
    bool tools_list_changed;
    char** roots;
    u32 root_count;

    // modern list-change subscription
    u64 listen_id;
    u32 listen_failures;
    void* listen_timer;     // PTP_TIMER: reopens the HTTP listen stream
};

// Transports. start: false with a message; the JrpcConn is created by the transport (it owns the send side).
bool mcp_stdio_start(McpClient* c, const McpClientOpts* o, char* err, u32 cap);
void mcp_stdio_shutdown(McpClient* c);
bool mcp_http_start(McpClient* c, const McpClientOpts* o, char* err, u32 cap);
void mcp_http_shutdown(McpClient* c);
void mcp_http_free(McpClient* c);
// Legacy HTTP: opens the optional GET stream for server-initiated messages (once the session is initialized).
void mcp_http_open_get(McpClient* c);

// Protocol callbacks the transports wire into their JrpcHandlers (client.cpp).
void mcp_client_on_request(void* user, JrpcConn* conn, const JrpcId* id, const char* method, const JsonDoc* d, u32 params);
void mcp_client_on_notification(void* user, const char* method, const JsonDoc* d, u32 params);
void mcp_client_on_transport_closed(McpClient* c, const char* why);

// Writes "_meta": {...} for a modern request (nothing for legacy) into an open params object.
void mcp_write_meta(McpClient* c, JsonWriter* w);
