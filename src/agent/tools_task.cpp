// task: starts a subagent (agent/subagent.cpp). The agent loop runs these calls itself (it needs the call id and
// the session, and runs up to TASK_PAR_MAX of them at once), so the table row's handler only reports misuse.
#include "agent/tool.h"

static void run_task(ToolCtx*, const JsonDoc*, u32, ToolResult* out) {
    tres_error(out, "The task tool is only available inside an agent session");
}

static const ToolDef s_task = {
    "task",
    "Starts a subagent (fresh context, same tools except task) that returns only its final message. "
    "Up to 4 calls in one message run in parallel. Sees only prompt: include full goal, owned files, interfaces, "
    "constraints, and what to report. Parallel subagents share the workspace: never assign the same file to two.",
    R"J({"type":"object","properties":{)J"
    R"J("description":{"type":"string","description":"Short label (3-6 words)"},)J"
    R"J("prompt":{"type":"string","description":"Self-contained task prompt"},)J"
    R"J("model":{"type":"string","description":"Optional model id (default: yours)"}},)J"
    R"J("required":["description","prompt"]})J",
    TOOL_EXEC,
    nullptr,
    run_task,
};
TOOL_REGISTER(s_task);
