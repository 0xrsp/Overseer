// todo_write: the session's task list (replaced as a whole on every call; the UI pins it above the transcript).
#include "agent/tool.h"
#include "core/str.h"
#include <string.h>

static const char* const s_status[] = { "pending", "in_progress", "completed" };

static void run_todo_write(ToolCtx* ctx, const JsonDoc* a, u32 o, ToolResult* out) {
    if (!ctx->todos) { tres_error(out, "The todo list is not available in this session"); return; }
    const u32 list = json_get(a, o, "todos");
    if (json_kind(a, list) != JSON_ARRAY) { tres_error(out, "todos must be an array of {content, status}"); return; }
    if (a->nodes.data[list].count > TODO_MAX) { tres_error(out, "Too many todos (max %u); merge small steps", TODO_MAX); return; }
    TodoList next = {};
    u32 index = 0, counts[3] = {};
    for (u32 n = a->nodes.data[list].first; n != JSON_NONE; n = a->nodes.data[n].next) {
        ++index;
        const char* content = json_kind(a, n) == JSON_OBJECT ? targ_str(a, n, "content") : nullptr;
        const char* status = json_kind(a, n) == JSON_OBJECT ? targ_str(a, n, "status") : nullptr;
        if (!content || !*content) { tres_error(out, "Todo #%u needs a non-empty content string", index); return; }
        u8 st = 0xFF;
        for (u8 i = 0; i < 3; ++i)
            if (status && !strcmp(status, s_status[i])) st = i;
        if (st == 0xFF) { tres_error(out, "Todo #%u: status must be pending, in_progress or completed", index); return; }
        TodoItem* it = &next.items[next.count++];
        str_copy(it->content, sizeof(it->content), content);
        for (char* c = it->content; *c; ++c)
            if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
        it->status = st;
        ++counts[st];
    }
    next.version = ctx->todos->version + 1;
    *ctx->todos = next;
    tres_printf(out, "Todo list updated: %u pending, %u in progress, %u completed.", counts[TODO_PENDING], counts[TODO_IN_PROGRESS],
                counts[TODO_COMPLETED]);
    if (counts[TODO_IN_PROGRESS] > 1) tres_printf(out, " Keep only one task in_progress at a time.");
}

static const ToolDef s_todo_write = {
    "todo_write",
    "Replaces the task list shown to the user. Use it for work with 3 or more steps: write the steps up front, mark "
    "one in_progress before starting it, and completed right after finishing it (don't batch). Send the full list "
    "every time. Skip it for single quick tasks.",
    R"J({"type":"object","properties":{"todos":{"type":"array","items":{"type":"object","properties":{)J"
    R"J("content":{"type":"string","description":"The task, imperative form (\"Fix the parser\")"},)J"
    R"J("status":{"type":"string","enum":["pending","in_progress","completed"]}},)J"
    R"J("required":["content","status"]}}},"required":["todos"]})J",
    TOOL_READONLY,
    nullptr,
    run_todo_write,
};
TOOL_REGISTER(s_todo_write);
