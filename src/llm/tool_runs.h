#pragma once
// Runs of tool calls in a row, which the chat folds into one group row. The caller feeds every part it shows in
// order (transcript parts, then the live stream), classified by what the chat draws for it; a run is two or more
// calls with nothing visible between them, and spans from its first to its last call.
#include "core/types.h"
#include "core/vec.h"

enum ToolRunClass : u8 {
    TRC_CALL,       // a tool call
    TRC_PASS,       // draws nothing (results shown in their call's row, empty text) or folds with the run (thinking)
    TRC_BREAK,      // anything else visible: text, notices, attachments, a message footer
};

constexpr u32 TOOL_RUN_MIN = 2;     // calls needed to fold

struct ToolRun {
    u32 first, last;    // positions of the first / last call
    u32 calls;
};

// Scan state between feeds: the run still open at the end of what was fed so far (copy it to continue elsewhere).
struct ToolRunScan {
    ToolRun open;       // calls == 0: none
};

// Feeds the part at position `pos`; a run it ends goes to `out` when it has TOOL_RUN_MIN calls.
void tool_runs_add(ToolRunScan* s, u32 pos, u8 cls, Vec<ToolRun>* out);
// Ends the open run (end of the input).
void tool_runs_close(ToolRunScan* s, Vec<ToolRun>* out);
