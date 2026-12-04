// STUB until the harness backends exist. The harness agent deletes this file.
#include "agent/harness.h"
#include "agent/loop_internal.h"

void harness_run_turn(AgentSession* s) { loop_fail(s, "Harness accounts (Claude Code / Codex / Antigravity) aren't supported yet"); }
void harness_session_close(AgentSession*) {}
