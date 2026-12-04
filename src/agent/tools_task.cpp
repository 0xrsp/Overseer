// task: starts a subagent (agent/subagent.cpp). The agent loop runs these calls itself (it needs the call id and
// the session, and runs up to TASK_PAR_MAX of them at once), so the table row's handler only reports misuse.
#include "agent/tool.h"

static void run_task(ToolCtx*, const JsonDoc*, u32, ToolResult* out) {
    tres_error(out, "The task tool is only available inside an agent session");
}

static const ToolDef s_task = {
    "task",
    "Starts a subagent: a separate agent with a fresh context and the same tools (except task) that works on one "
    "self-contained task and returns only its final message to you. Use it to get independent pieces of work done "
    "in parallel (parts of a feature in separate files, independent fixes, tests for separate units) and for broad "
    "searches and investigations whose details you don't need in your own context: several task calls in one "
    "message run at the same time (up to 4). The subagent sees only `prompt`, not this conversation: include every "
    "detail it needs (goal, the files it owns, the interfaces it shares with the others, the worktree folder if you "
    "use one, constraints, whether to build or run tests, what to report back). Subagents running at the same time "
    "share the files: never give two of them the same file. Their edits are checkpointed like yours.",
    R"J({"type":"object","properties":{)J"
    R"J("description":{"type":"string","description":"Short label for the user (3-6 words)"},)J"
    R"J("prompt":{"type":"string","description":"The complete task for the subagent"},)J"
    R"J("model":{"type":"string","description":"Optional model id for the subagent (same account); default: yours"}},)J"
    R"J("required":["description","prompt"]})J",
    TOOL_EXEC,
    nullptr,
    run_task,
};
TOOL_REGISTER(s_task);
