#pragma once
// Harness backends (DESIGN.md §1): a session whose account is ACCT_HARNESS runs its turns in the vendor's own agent
// (Claude Code via claude-agent-acp, Codex via codex-acp, Antigravity via `agy acp`) over ACP (acp/acp.h). The
// native loop calls harness_run_turn on the session's worker thread after the user message was committed; it
// streams the agent's updates into the session (live accumulator, transcript, status), maps ACP permission
// requests to SS_PERMISSION, and returns when the prompt turn ends (or the user stops it).
struct AgentSession;

void harness_run_turn(AgentSession* s);
// Called by sess_close: ends the session's agent process (if any).
void harness_session_close(AgentSession* s);
