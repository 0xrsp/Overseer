#pragma once
// Shared by acp_client.cpp (lifecycle, sessions, prompts), acp_update.cpp (decoding) and acp_fs.cpp (agent → client
// requests).
#include "acp/acp.h"
#include "zc/proc.h"
#include "zc/jsonrpc.h"
#include "zc/log_ring.h"
#include <windows.h>

constexpr u32 ACP_MAX_SESSIONS = 32;
constexpr u32 ACP_MAX_CHILDREN = 64;
constexpr u32 ACP_MAX_SESSION_DIRS = 8;
constexpr u32 ACP_MAX_PENDING_PERMS = 64;
constexpr u32 ACP_PATH_CAP = 1024;

struct AcpSessionRoots {
    bool used;
    char id[128];
    char cwd[ACP_PATH_CAP];
    char dirs[ACP_MAX_SESSION_DIRS][ACP_PATH_CAP];
    u32 dir_count;
};

struct AcpChildSession {
    bool used;
    char child_id[128];
    char root_id[128];
    char cwd[ACP_PATH_CAP];
};

struct AcpPendingPerm {
    bool used;
    u64 token;
    JrpcId id;
    char session_id[128];
};

// Scratch the reader thread decodes updates into (one notification at a time).
struct AcpScratch {
    AcpToolContent content[ACP_MAX_TOOL_CONTENT];
    AcpLocation locations[ACP_MAX_LOCATIONS];
    AcpPlanEntry plan[ACP_MAX_PLAN];
    AcpCommand commands[ACP_MAX_COMMANDS];
    AcpConfig config;
    Vec<char> raw_in, raw_out;
};

struct AcpClient {
    JrpcConn* conn;
    Proc proc;
    void* eof_wait;
    LogRing log;
    AcpEvents ev;
    AcpAgentInfo info;
    u32 request_timeout;
    volatile LONG closing;

    SRWLOCK lock;                       // sessions, children, perms, next_token
    AcpSessionRoots sessions[ACP_MAX_SESSIONS];
    AcpChildSession children[ACP_MAX_CHILDREN];
    AcpPendingPerm perms[ACP_MAX_PENDING_PERMS];
    u64 next_token;
    char** roots;
    u32 root_count;
    char** ro_roots;
    u32 ro_root_count;

    AcpScratch* scratch;                // reader thread only
};

// acp_update.cpp
void acp_on_update(AcpClient* c, const JsonDoc* d, u32 params);
// Decoders shared with the session calls. Return false when the node isn't there / malformed.
bool acp_decode_tool_call(AcpClient* c, const JsonDoc* d, u32 obj, bool update, AcpToolCall* out);
bool acp_decode_config(const JsonDoc* d, u32 arr, AcpConfig* out);
bool acp_decode_modes(const JsonDoc* d, u32 obj, AcpModes* out);
bool acp_decode_models(const JsonDoc* d, u32 obj, AcpModels* out);
const char* acp_str(const JsonDoc* d, u32 obj, const char* key);   // "" when absent / not a string

// acp_fs.cpp: agent → client requests (fs, permissions, $/cancel_request)
void acp_on_request(void* user, JrpcConn* conn, const JrpcId* id, const char* method, const JsonDoc* d, u32 params);
// acp_client.cpp
void acp_register_session(AcpClient* c, const char* id, const AcpSessionParams* p);
void acp_register_child(AcpClient* c, const char* parent_id, const char* child_id, const char* cwd);
