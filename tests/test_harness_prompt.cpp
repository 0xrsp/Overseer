// Harness instructions (agent/harness_prompt.cpp): the fixed sections every harness agent gets.
#include "agent/harness_internal.h"
#include "test.h"
#include <string.h>

TEST(test_harness_prompt_fixed, "harness prompt: parallel work and no-attribution commit rule for every harness") {
    TurnCopy t = {};
    const u8 harnesses[] = { HARNESS_CLAUDE, HARNESS_CODEX, HARNESS_AGY };
    for (u8 h : harnesses) {
        Vec<char> out = {};
        hprompt_instructions(&t, h, &out);
        buf_append(&out, "", 1);
        const char* s = out.data ? out.data : "";
        CHECKF(!strncmp(s, "# Instructions from Overseer\n", 29), "%s", s);
        const char* par = strstr(s, "\n## Parallel work\n");
        const char* com = strstr(s, "\n## Commits\n\nNever add attribution to commits or pull requests: no Co-Authored-By");
        CHECKF(par && com && par < com, "%s", s);
        vec_free(&out);
    }
}
