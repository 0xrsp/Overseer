// A project's instructions file joins its saved instructions (prompt_project_instructions): relative / absolute
// paths, notes for files that can't be read, network paths never touched.
#include "agent/fsutil.h"
#include "project/prompt.h"
#include "zc/str.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static void put_file(const char* dir, const char* name, const char* text) {
    char path[PATH_CAP], err[256];
    snprintf(path, sizeof(path), "%s\\%s", dir, name);
    CHECKF(fs_write_atomic(path, text, (u32)strlen(text), err, sizeof(err)), "%s", err);
}

TEST(test_prompt_project_file, "prompt: project instructions file joins the saved instructions") {
    char root[PATH_CAP], abs[PATH_CAP], want[2 * PATH_CAP];
    test_temp_path8("prompt-instr-file", root, sizeof(root));
    put_file(root, "notes.md", "\xEF\xBB\xBF# Notes\r\nUse tabs.\r\n\r\n");
    put_file(root, "empty.md", " \n\n");
    snprintf(abs, sizeof(abs), "%s\\notes.md", root);
    Vec<char> out = {};

    // Relative to the main folder, after the saved text (trailing blank space of both trimmed).
    prompt_project_instructions("Saved rule.\n\n", root, "notes.md", &out);
    snprintf(want, sizeof(want), "Saved rule.\n\nFrom %s:\n\n# Notes\nUse tabs.", abs);
    CHECKF(out.data && !strcmp(out.data, want), "got [%s]", out.data ? out.data : "(null)");

    // Absolute, no saved text; forward slashes are fine too.
    char fwd[PATH_CAP];
    str_copy(fwd, sizeof(fwd), abs);
    for (char* c = fwd; *c; ++c)
        if (*c == '\\') *c = '/';
    prompt_project_instructions("", root, fwd, &out);
    snprintf(want, sizeof(want), "From %s:\n\n# Notes\nUse tabs.", abs);
    CHECKF(out.data && !strcmp(out.data, want), "got [%s]", out.data ? out.data : "(null)");

    // No file: just the saved text.
    prompt_project_instructions("Only saved.", root, "", &out);
    CHECK(out.data && !strcmp(out.data, "Only saved."));
    prompt_project_instructions(nullptr, root, nullptr, &out);
    CHECK(out.count == 0);

    // Missing / empty files and network or device paths leave a note instead of text.
    const char* bad[] = { "missing.md", "empty.md", "\\\\example.invalid\\share\\notes.md", "//example.invalid/share/x.md",
                          "\\\\.\\CON", "..\\..\\..\\..\\..\\..\\..\\..\\..\\..\\x:y.md" };
    for (u32 i = 0; i < ARRAY_COUNT(bad); ++i) {
        prompt_project_instructions("Saved.", root, bad[i], &out);
        CHECKF(out.data && str_starts_with(out.data, "Saved.\n\n[The project's instructions file ") && strstr(out.data, "couldn't be read"),
               "%s -> [%s]", bad[i], out.data ? out.data : "(null)");
    }
    // Relative without a main folder: nothing to resolve against.
    prompt_project_instructions("", "", "notes.md", &out);
    CHECK(out.data && str_starts_with(out.data, "[The project's instructions file notes.md couldn't be read"));
    vec_free(&out);
}
