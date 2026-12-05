// Harness instructions (agent/harness_prompt.cpp): the fixed sections every harness agent gets, and @import dedup.
#include "agent/fsutil.h"
#include "agent/harness_internal.h"
#include "test.h"
#include <stdio.h>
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

TEST(test_harness_prompt_imports, "harness prompt: @import shim files are deduplicated across harnesses") {
    char root[PATH_CAP], path[PATH_CAP], err[256];
    test_temp_path8("hprompt-imp", root, sizeof(root));
    snprintf(path, sizeof(path), "%s\\AGENTS.md", root);
    CHECKF(fs_write_atomic(path, "Shared project rules.\n", 22, err, sizeof(err)), "%s", err);
    snprintf(path, sizeof(path), "%s\\CLAUDE.md", root);
    CHECKF(fs_write_atomic(path, "@./AGENTS.md\n", 13, err, sizeof(err)), "%s", err);
    snprintf(path, sizeof(path), "%s\\GEMINI.md", root);
    CHECKF(fs_write_atomic(path, "@AGENTS.md\n", 11, err, sizeof(err)), "%s", err);

    TurnCopy t = {};
    t.root = root;
    t.read_agents_md = t.read_claude_md = t.read_gemini_md = true;

    const u8 harnesses[] = { HARNESS_CLAUDE, HARNESS_CODEX, HARNESS_AGY };
    for (u8 h : harnesses) {
        Vec<char> out = {};
        hprompt_instructions(&t, h, &out);
        buf_append(&out, "", 1);
        const char* s = out.data ? out.data : "";
        // None of the harnesses should get a redundant @import shim or re-injected AGENTS.md.
        CHECKF(!strstr(s, "@./AGENTS.md") && !strstr(s, "@AGENTS.md"), "harness %u got shim:\n%s", h, s);
        CHECKF(!strstr(s, "Shared project rules."), "harness %u got duplicate AGENTS.md:\n%s", h, s);
        vec_free(&out);
    }
}
