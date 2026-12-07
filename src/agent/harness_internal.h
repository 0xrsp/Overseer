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
    char name[64];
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
    bool hide_peregrine;        // Peregrine MCP state when the ACP session was opened

    SRWLOCK lock;               // guards info, perms, closed, done fields
    volatile bool loading;      // session/load replays: updates are ignored
    bool in_turn;               // updates go to the live accumulator (under s->lock)
    bool saw_rfd_subagents;     // agent emitted RFD subagent_update: skip Agent/Task tool-call fallback duplicates
    u32 gen;                    // live accumulator generation (bumped per turn / when a full accum is committed)
    u32 tool_index;             // next accum block index for tool rows (s->lock)
    AcpStreamState stream;
    Vec<HarnessTool> tools;     // this turn's tool calls (s->lock)
    f64 cost_seen;              // last cumulative cost the agent reported (s->lock)
    u64 turn_cost_micro;        // cost increase during the running turn (s->lock), booked at commit
    AcpTurnUsage turn_usage;    // tokens from the last prompt response (lock)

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
// Applies the session's model / effort / mode to the agent when they differ from its current values (at each
// turn start, and right after the user picks them while the agent is idle; `mode_only` during a turn, when the
// user switches the mode). The agent's answers are the truth (cached options updated); refusals come back as one
// line each in `notices` ("Couldn't set effort to High: …").
void hconn_apply_settings(HarnessConn* c, Vec<char>* notices, bool mode_only = false);
// The agent's current model id ("" unknown).
void hconn_model(HarnessConn* c, char* out, u32 cap);
// The agent's current thought-level value ("default", "high"; "" when it has no effort option).
void hconn_effort(HarnessConn* c, char* out, u32 cap);
// Copies the agent's current effort into the session status (SessStatus.agent_effort).
void hconn_note_effort(HarnessConn* c);

// Settings → agent changes (pure parts, tested).
enum HarnessSetting : u8 { HSET_MODEL, HSET_EFFORT, HSET_MODE };
struct HarnessChange {
    u8 what;                    // 0 config option, 1 session/set_model, 2 session/set_mode
    u8 setting;                 // HarnessSetting
    char id[64];                // config option id (what 0)
    char value[128];
    char name[128];             // the value's display name
};
// What has to change for the settings: model first, then effort (EFF_DEFAULT picks the agent's "default" value
// when it offers one and another value is current, so an earlier pin is cleared), then mode. A null / "" model and
// effort EFF_COUNT leave those as they are. Returns the count.
u32 hconn_plan_changes(const AcpSessionInfo* in, const char* model, u8 effort, u8 mode, HarnessChange* out);
// Sends one change; on success updates `info` with what the agent answered. False with the agent's error.
typedef bool (*HarnessSetFn)(void* user, const HarnessChange* ch, AcpSessionInfo* info, char* err, u32 cap);
// Applies the planned changes one at a time, planning again after each (a model switch changes the effort
// values). A refused change is reported once in `notices` and not retried. True when something changed.
bool hconn_apply_changes(AcpSessionInfo* info, const char* model, u8 effort, u8 mode, HarnessSetFn set, void* user, Vec<char>* notices);
// "Couldn't set effort to High: <error>".
void hconn_failure_text(const HarnessChange* ch, const char* err, char* out, u32 cap);

// ---- harness_events.cpp ----
AcpEvents hevents_make(HarnessConn* c);
// Turn bookkeeping around a prompt (worker).
void hevents_turn_begin(HarnessConn* c);
void hevents_turn_end(HarnessConn* c);
// Pops the oldest queued permission request; false when none.
bool hevents_take_perm(HarnessConn* c, HarnessPerm* out);
// Ends a prompt card the agent withdrew (answers it "deny" for the worker).
void hevents_withdraw_prompt(AgentSession* s);
// Commits what the live accumulator holds as one assistant message (s->lock taken inside) and persists it, with
// the effort the agent ran at and the turn's token usage; books the turn's usage / cost on the account.
u32 hevents_commit(HarnessConn* c, const char* model, u8 stop, u8 effort);
// Notice rows in the live reply (failed setting changes at the turn's start).
void hevents_notice(HarnessConn* c, const char* text);
// The agent's process tree ended: the background tasks it reported running are marked killed (takes ext_jobs.lock).
void hevents_ext_jobs_killed(AgentSession* s, u64 now);

// ---- harness_mcp.cpp ----
constexpr u32 HARNESS_LOCAL_MCP_MAX = 4;
struct HarnessMcpRows {                 // AcpMcpServer rows for session/new (strings point into the struct)
    AcpMcpServer rows[HARNESS_LOCAL_MCP_MAX];
    u32 count;
    char exe[1024];
    char names[HARNESS_LOCAL_MCP_MAX][64];
    char pipes[HARNESS_LOCAL_MCP_MAX][256];
    const char* args[HARNESS_LOCAL_MCP_MAX][4];
    char caller[40];
};
// Snapshot of the registered in-process servers as `<exe> --mcp-bridge <pipe> --mcp-caller <token>` stdio rows
// (`caller`: the session's sess_token; null / "" leaves the flag out); returns the count.
u32 hmcp_servers(HarnessMcpRows* out, const char* caller);

// ---- harness_prompt.cpp ----
// Instructions to append (global + project saved text + instruction files this harness doesn't read itself + the
// worktree rule in git projects).
void hprompt_instructions(const TurnCopy* t, u8 harness, Vec<char>* out);
// Prompt blocks for the last user message (+ context / recap blocks first). Strings point into `t` / `keep`.
u32 hprompt_blocks(HarnessConn* c, const Transcript* t, const char* context, Vec<AcpBlock>* out, Vec<char*>* keep);
// Short recap of the conversation before the last user message ("" when there is none).
void hprompt_recap(const Transcript* t, Vec<char>* out);

// harness_models.cpp / harness_store.cpp: agent/harness_models.h (kept apart: project/paths.h and agent/glob.h
// both define PATH_CAP).
