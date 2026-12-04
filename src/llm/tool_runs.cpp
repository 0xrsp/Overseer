#include "llm/tool_runs.h"

void tool_runs_close(ToolRunScan* s, Vec<ToolRun>* out) {
    if (s->open.calls >= TOOL_RUN_MIN) vec_push(out, s->open);
    s->open = {};
}

void tool_runs_add(ToolRunScan* s, u32 pos, u8 cls, Vec<ToolRun>* out) {
    if (cls == TRC_BREAK) {
        tool_runs_close(s, out);
    } else if (cls == TRC_CALL) {
        if (!s->open.calls) s->open.first = pos;
        s->open.last = pos;
        ++s->open.calls;
    }
}
