#include "llm/tool_runs.h"
#include "test.h"

static void feed(ToolRunScan* s, const u8* cls, u32 base, u32 n, Vec<ToolRun>* out) {
    for (u32 i = 0; i < n; ++i) tool_runs_add(s, base + i, cls[i], out);
}

TEST(test_tool_runs, "llm: runs of tool calls in a row") {
    // text, call, result, thinking, call, call, (thinking after the last call), text, call (alone), text
    const u8 a[] = { TRC_BREAK, TRC_CALL, TRC_PASS, TRC_PASS, TRC_CALL, TRC_CALL, TRC_PASS, TRC_BREAK, TRC_CALL, TRC_BREAK };
    Vec<ToolRun> out = {};
    ToolRunScan s = {};
    feed(&s, a, 0, ARRAY_COUNT(a), &out);
    tool_runs_close(&s, &out);
    CHECK(out.count == 1);
    CHECK(out.data[0].first == 1 && out.data[0].last == 5 && out.data[0].calls == 3);   // trailing thinking stays out

    // A run open at the end of the transcript continues into the live stream (a copy of the scan state), or ends there.
    out.count = 0;
    s = {};
    const u8 tr[] = { TRC_BREAK, TRC_CALL, TRC_PASS };
    feed(&s, tr, 0, ARRAY_COUNT(tr), &out);
    CHECK(out.count == 0 && s.open.calls == 1);
    ToolRunScan live = s;
    const u8 lv[] = { TRC_PASS, TRC_CALL, TRC_PASS };
    feed(&live, lv, 3, ARRAY_COUNT(lv), &out);
    tool_runs_close(&live, &out);
    CHECK(out.count == 1 && out.data[0].first == 1 && out.data[0].last == 4 && out.data[0].calls == 2);
    out.count = 0;
    ToolRunScan none = s;
    tool_runs_close(&none, &out);
    CHECK(out.count == 0);      // a single call doesn't fold

    // Two runs split by a break.
    out.count = 0;
    s = {};
    const u8 b[] = { TRC_CALL, TRC_CALL, TRC_BREAK, TRC_CALL, TRC_PASS, TRC_CALL };
    feed(&s, b, 10, ARRAY_COUNT(b), &out);
    tool_runs_close(&s, &out);
    CHECK(out.count == 2);
    CHECK(out.data[0].first == 10 && out.data[0].last == 11);
    CHECK(out.data[1].first == 13 && out.data[1].last == 15);
    vec_free(&out);
}
