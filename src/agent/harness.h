#pragma once
// Harness backends (DESIGN.md §1): a session whose account is ACCT_HARNESS runs its turns in the vendor's own agent
// (Claude Code via claude-agent-acp, Codex via codex-acp, Antigravity via `agy acp`) over ACP (acp/acp.h). The
// native loop calls harness_run_turn on the session's worker thread after the user message was committed; it
// streams the agent's updates into the session (live accumulator, transcript, status), maps ACP permission
// requests to SS_PERMISSION, and returns when the prompt turn ends (or the user stops it).
//
// Per session: one agent process + one ACP session, started on the first turn (cwd = project root, the account's
// config dir in CLAUDE_CONFIG_DIR / CODEX_HOME) and reused by later turns. The ACP session id is kept beside the
// session's checkpoints (harness.txt) so a reopened session continues with session/load when the agent supports
// it; otherwise a new ACP session gets a short recap of the conversation in its first prompt.
//
// Instructions (DESIGN §7) are always appended, never replace the harness's own prompt: ACP `systemPrompt`
// (append) when the agent advertises it; else Claude: `_meta.systemPrompt.append`; Codex: CODEX_CONFIG
// {"developer_instructions"}; Antigravity: context block in the first prompt.
//
// Agent output is display-only in the transcript: messages / thoughts as text / thinking parts, tool calls as
// PART_TOOL_CALL + PART_TOOL_RESULT with PF_SERVER_TOOL (provider PROV_HARNESS: no native adapter sends them).
#include "zc/types.h"

struct AgentSession;

void harness_run_turn(AgentSession* s);
// Worker: the session's agent is up for the turn's account (s->cur); false = the next turn starts it (and the
// agent gets the current instructions then).
bool harness_running(AgentSession* s);

// Our in-process MCP servers offered to harness agents (any thread): the agent starts `<this exe> --mcp-bridge
// <pipe>` as a stdio MCP server named `server_name`. Registered by the app when the server's pipe host is up
// (app/browser_mcp.cpp); new harness sessions pick it up. A null / empty pipe removes the entry.
void harness_set_local_mcp(const char* server_name, const char* pipe_name);
// Called by sess_close: ends the session's agent process (if any).
void harness_session_close(AgentSession* s);
// Worker, between turns (sess_release_agent): ends the idle agent unless something in its process tree still runs
// a shell (a background command) or it can't load sessions; the next turn starts it again and loads the ACP
// session. True when it ended.
bool harness_release(AgentSession* s);
// Worker, between turns: applies changed model / effort / mode settings to the session's running agent right away
// (queued by sess_set_settings while the agent is up and idle). Refusals become a notice in the transcript.
void harness_apply_settings(AgentSession* s);

// ---- what the agent advertised (per account, cached after its last session/new; thread-safe) ----
constexpr u32 HARNESS_MAX_MODELS = 64;
constexpr u32 HARNESS_MAX_CHOICES = 16;

struct HarnessChoice {
    char id[128];
    char name[128];
};
struct HarnessOptions {
    u32 account;
    u8 harness;
    char agent_name[64], agent_version[64];
    HarnessChoice models[HARNESS_MAX_MODELS];
    u32 model_count;
    char model[128];                // current
    HarnessChoice efforts[HARNESS_MAX_CHOICES];     // thought-level values, as advertised
    u32 effort_count;
    u8 effort_mask;                 // Effort bits the values map to (llm/ids.h)
    char effort[128];               // current value
    HarnessChoice modes[HARNESS_MAX_CHOICES];
    u32 mode_count;
    char mode[128];                 // current
    u64 updated_ms;
};

// False (out zeroed) until a session of this account reached session/new.
bool harness_options(u32 account, HarnessOptions* out);
// Drops the cached options of a removed account.
void harness_options_forget(u32 account);
// The agent value (thought level) for an Effort, or null when none matches. Pure.
const char* harness_effort_value(const HarnessOptions* o, u8 effort);
// Effort for an advertised value id / name ("low", "Extra", "xhigh" ...); EFF_DEFAULT when unknown. Pure.
u8 harness_effort_from_value(const char* value);

// ---- plan usage on demand (harness_usage.cpp; thread-safe) ----
// Refreshes the account's plan usage (acct/plan_usage.h) in the background through the agent's local `/usage`
// command (Claude Code; no model turn): a short-lived agent with the account's environment in a scratch folder,
// a titled throw-away ACP session (deleted afterwards). Skipped while one runs or when the last one finished less
// than `min_age_ms` ago. Codex / Antigravity: the store gets a "not reported" note. `on_done` (any thread, may be
// null) runs when it finished. False when nothing was started.
struct Account;
bool harness_usage_refresh(const Account* a, u32 min_age_ms, void (*on_done)());

// ---- status for the UI (thread-safe) ----
struct HarnessRunInfo {
    char agent_name[64], agent_version[64];     // from the last initialize of this harness
    char last_error[512];                       // last start / turn failure ("" none)
    u64 last_error_ms;
};
void harness_run_info(u8 harness, HarnessRunInfo* out);
