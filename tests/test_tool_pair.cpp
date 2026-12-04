#include "llm/tool_pair.h"
#include "llm/transcript.h"
#include "test.h"

TEST(test_tool_pair, "llm: tool call / result pairing inside one message") {
    // Harness message: text, call a, its result, call b (no result yet), a re-sent result for a, an orphan result.
    const ToolPairPart parts[] = {
        { PART_TEXT, "" },
        { PART_TOOL_CALL, "a" },
        { PART_TOOL_RESULT, "a" },
        { PART_TOOL_CALL, "b" },
        { PART_TOOL_RESULT, "a" },
        { PART_TOOL_RESULT, "zz" },
        { PART_TOOL_CALL, nullptr },
        { PART_TOOL_RESULT, "" },
    };
    u32 pair[8];
    tool_pair(parts, 8, pair);
    CHECK(pair[0] == ~0u);
    CHECK(pair[1] == 4);                    // the call shows the last result with its id
    CHECK(pair[2] == 1 && pair[4] == 1);    // both results belong to the call (never their own row)
    CHECK(pair[3] == ~0u);                  // still running
    CHECK(pair[5] == ~0u);                  // orphan: drawn as its own row
    CHECK(pair[6] == ~0u && pair[7] == ~0u);

    // A result before its call (out of order) and a duplicate call: the first call owns the result.
    const ToolPairPart odd[] = { { PART_TOOL_RESULT, "x" }, { PART_TOOL_CALL, "x" }, { PART_TOOL_CALL, "x" } };
    u32 p2[3];
    tool_pair(odd, 3, p2);
    CHECK(p2[0] == 1 && p2[1] == 0 && p2[2] == ~0u);

    // Native message: calls only (results come in the next user message).
    const ToolPairPart native[] = { { PART_TOOL_CALL, "c1" }, { PART_TOOL_CALL, "c2" } };
    u32 p3[2];
    tool_pair(native, 2, p3);
    CHECK(p3[0] == ~0u && p3[1] == ~0u);
}
