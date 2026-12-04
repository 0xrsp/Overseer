#pragma once
// Internals of the harness backends (agent/harness.h), shared by harness*.cpp.
//
// Threads: the session's worker runs harness_run_turn (start, session setup, prompt, waits); the ACP reader thread
// runs the event callbacks (harness_events.cpp), which write the session's live accumulator / todos / status under
// the session's exclusive lock and hand permission requests to the worker through `perm_ev`.
#include "acp/acp.h"
#include "agent/harness.h"
#include "agent/harness_models.h"
#include "agent/loop_internal.h"

constexpr u32 HARNESS_PERM_QUEUE = 8;
constexpr u32 HARNESS_TOOL_INDEX = 0x10000u;    // accum block indices of tool rows (acp_stream uses 0..)

struct HarnessTool {
    char id[128];
    u32 gen;                    // accum generation the indices belong to
    u32 call_index;             // accum block index of the call (~0u none)
    u32 result_index;           // ~0u until the first content / final status
    u8 kind;                    // AcpToolKind
    char title[128];
    char detail[256];           // first location, for permission prompts that name only the id
};

struct HarnessPerm {
    u64 token;
    char tool_id[128];
    AcpPermissionRequest req;   // tool pointers cleared (only valid in the callback)
    char title[256];
    char kind[16];
    char detail[512];           // first location / raw input, for the prompt card
};

struct HarnessConn {
    AgentSession* s;
    AcpClient* client;
    u8 harness;
    u32 account;
    char sid[128];
    AcpSessionInfo* info;       // heap: modes / config / models, kept current from updates (lock)
    bool first_prompt;          // the next prompt is the first of this ACP session
    bool deliver_context;       // instructions go into the first prompt (no system prompt channel)
    bool need_recap;            // a new ACP session in a conversation that already has messages

    SRWLOCK lock;               // guards info, perms, closed, done fields
    volatile bool loading;      // session/load replays: updates are ignored
    bool in_turn;               // updates go to the live accumulator (under s->lock)
    u32 gen;                    // live accumulator generation (bumped per turn / when a full accum is committed)
    u32 tool_index;             // next accum block index for tool rows (s->lock)
    AcpStreamState stream;
    Vec<HarnessTool> tools;     // this turn's tool calls (s->lock)
    f64 cost_seen;              // last cumulative cost the agent reported (s->lock)

    HarnessPerm perms[HARNESS_PERM_QUEUE];
    u32 perm_count;
    u64 perm_showing;           // token on screen (worker)
    HANDLE perm_ev;             // auto reset: a permission request was queued
    HANDLE done_ev;             // manual reset: the prompt ended
    u32 turn_seq;
    u8 stop;
    char stop_err[600];
    volatile bool closed;
    char closed_why[512];
    char instructions_env[64];  // "CODEX_CONFIG" when the instructions went in through the environment
};

// ---- harness_conn.cpp ----
// Starts the agent and opens / loads the ACP session. False with a message (the connection is closed).
bool hconn_open(AgentSession* s, HarnessConn* c, char* err, u32 cap);
void hconn_close(HarnessConn* c);
// Applies the session's model / effort / mode to the agent when they differ from its current values.
void hconn_apply_settings(HarnessConn* c);
// The agent's current model id ("" unknown).
void hconn_model(HarnessConn* c, char* out, u32 cap);

// ---- harness_events.cpp ----
AcpEvents hevents_make(HarnessConn* c);
// Turn bookkeeping around a prompt (worker).
void hevents_turn_begin(HarnessConn* c);
void hevents_turn_end(HarnessConn* c);
// Pops the oldest queued permission request; false when none.
bool hevents_take_perm(HarnessConn* c, HarnessPerm* out);
// Ends a prompt card the agent withdrew (answers it "deny" for the worker).
void hevents_withdraw_prompt(AgentSession* s);
// Commits what the live accumulator holds as one assistant message (s->lock taken inside) and persists it.
u32 hevents_commit(HarnessConn* c, const char* model, u8 stop);

// ---- harness_mcp.cpp ----
constexpr u32 HARNESS_LOCAL_MCP_MAX = 4;
struct HarnessMcpRows {                 // AcpMcpServer rows for session/new (strings point into the struct)
    AcpMcpServer rows[HARNESS_LOCAL_MCP_MAX];
    u32 count;
    char exe[1024];
    char names[HARNESS_LOCAL_MCP_MAX][64];
    char pipes[HARNESS_LOCAL_MCP_MAX][256];
    const char* args[HARNESS_LOCAL_MCP_MAX][2];
};
// Snapshot of the registered in-process servers as `<exe> --mcp-bridge <pipe>` stdio rows; returns the count.
u32 hmcp_servers(HarnessMcpRows* out);

// ---- harness_prompt.cpp ----
// Instructions to append (global + project saved text + instruction files this harness doesn't read itself).
void hprompt_instructions(const TurnCopy* t, u8 harness, Vec<char>* out);
// Prompt blocks for the last user message (+ context / recap blocks first). Strings point into `t` / `keep`.
u32 hprompt_blocks(HarnessConn* c, const Transcript* t, const char* context, Vec<AcpBlock>* out, Vec<char*>* keep);
// Short recap of the conversation before the last user message ("" when there is none).
void hprompt_recap(const Transcript* t, Vec<char>* out);

// harness_models.cpp / harness_store.cpp: agent/harness_models.h (kept apart: project/paths.h and agent/glob.h
// both define PATH_CAP).
