#include "zc/str.h"
#include "shell/launch.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static bool ends_with_ci(const char* s, const char* suffix) {
    const size_t n = strlen(s), m = strlen(suffix);
    return n >= m && str_ieq(s + n - m, suffix);
}

TEST(test_shell_env_merge, "shell: terminal environment extras") {
    char out[256];
    const char* extras[] = { "CLAUDE_CONFIG_DIR=C:\\Data\\harness\\3", "msystem=UCRT64", "EMPTY=" };
    CHECK(shell_env_merge("CHERE_INVOKING=1\r\nMSYSTEM=MINGW64\n\n", extras, 3, out, sizeof(out)));
    CHECKF(!strcmp(out, "CHERE_INVOKING=1\nmsystem=UCRT64\nCLAUDE_CONFIG_DIR=C:\\Data\\harness\\3\nEMPTY=\n"), "got '%s'", out);
    CHECK(shell_env_merge(nullptr, nullptr, 0, out, sizeof(out)) && !strcmp(out, ""));
    CHECK(shell_env_merge("A=1", nullptr, 0, out, sizeof(out)) && !strcmp(out, "A=1\n"));
    const char* later[] = { "A=2", "a=3" };
    CHECK(shell_env_merge("A=1\nB=x=y", later, 2, out, sizeof(out)) && !strcmp(out, "a=3\nB=x=y\n"));

    // Malformed entries are refused (no silent partial environment).
    const char* bad[][1] = { { "NOEQUALS" }, { "=C:=C:\\" }, { "A=1\nB=2" }, { "A=1\r" }, { "" } };
    for (u32 i = 0; i < ARRAY_COUNT(bad); ++i) CHECKF(!shell_env_merge("X=1", bad[i], 1, out, sizeof(out)) && !out[0], "bad %u", i);
    const char* null_entry[] = { nullptr };
    CHECK(!shell_env_merge(nullptr, null_entry, 1, out, sizeof(out)));
    CHECK(!shell_env_merge("broken line", nullptr, 0, out, sizeof(out)));
    // Doesn't fit.
    CHECK(!shell_env_merge("ABC=123", nullptr, 0, out, 8) && !out[0]);
    CHECK(shell_env_merge("ABC=123", nullptr, 0, out, 9) && !strcmp(out, "ABC=123\n"));
}

TEST(test_shell_program_cmdline, "shell: program command lines") {
    char out[512];
    CHECK(shell_program_cmdline("C:\\Tools\\codex.exe", "login", out, sizeof(out)) && !strcmp(out, "C:\\Tools\\codex.exe login"));
    CHECK(shell_program_cmdline("C:\\Program Files\\x\\claude.exe", nullptr, out, sizeof(out)));
    CHECK(!strcmp(out, "\"C:\\Program Files\\x\\claude.exe\""));
    CHECK(shell_program_cmdline("C:\\Users\\a b\\npm\\agy.CMD", "login --x", out, sizeof(out)));
    CHECKF(strstr(out, " /c \"\"C:\\Users\\a b\\npm\\agy.CMD\" login --x\"") && ends_with_ci(out, "\""), "got '%s'", out);
    CHECK(!shell_program_cmdline("", nullptr, out, sizeof(out)) && !out[0]);
    CHECK(!shell_program_cmdline("C:\\Tools\\codex.exe", "login", out, 20));
    CHECK(shell_program_cmdline("C:\\Tools\\codex.exe", "login", out, 25));
}

TEST(test_shell_quote_path, "shell: quoting") {
    char out[256];
    CHECK(shell_quote_path("C:\\Windows\\System32\\cmd.exe", out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\cmd.exe"));
    CHECK(shell_quote_path("C:\\Program Files\\Git\\bin\\bash.exe", out, sizeof(out)));
    CHECK(!strcmp(out, "\"C:\\Program Files\\Git\\bin\\bash.exe\""));
    CHECK(shell_quote_path("\"C:\\a b\\x.exe\"", out, sizeof(out)) && !strcmp(out, "\"C:\\a b\\x.exe\""));
    CHECK(!shell_quote_path("C:\\a b", out, 8));
    CHECK(shell_quote_path("C:\\a b", out, 9) && !strcmp(out, "\"C:\\a b\""));
}
