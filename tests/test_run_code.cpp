// shell/run_code.h: fence -> shell, code block -> typed input.
#include "test.h"
#include "shell/run_code.h"
#include <string.h>

static u8 fence(const char* s) { return run_shell_from_fence(s, (u32)strlen(s)); }

TEST(test_run_shell_from_fence, "run: fence language -> shell") {
    CHECK(fence("bash") == RUN_BASH);
    CHECK(fence("SH") == RUN_BASH);
    CHECK(fence("shell") == RUN_BASH);
    CHECK(fence("zsh") == RUN_BASH);
    CHECK(fence("powershell") == RUN_POWERSHELL);
    CHECK(fence("PowerShell") == RUN_POWERSHELL);
    CHECK(fence("ps1") == RUN_POWERSHELL);
    CHECK(fence("pwsh") == RUN_PWSH);
    CHECK(fence("cmd") == RUN_CMD);
    CHECK(fence("bat") == RUN_CMD);
    CHECK(fence("console") == RUN_NONE);        // prompts + output, not a script
    CHECK(fence("shellsession") == RUN_NONE);
    CHECK(fence("python") == RUN_NONE);
    CHECK(fence("bas") == RUN_NONE);
    CHECK(fence("bashx") == RUN_NONE);
    CHECK(fence("") == RUN_NONE);
    CHECK(run_shell_from_fence(nullptr, 4) == RUN_NONE);
    CHECK(run_shell_name(RUN_NONE)[0] == 0);
    CHECK(!strcmp(run_shell_name(RUN_BASH), "Git Bash"));
}

static char g_out[RUN_CODE_MAX * 4 + 1];

static u8 input(const char* code, u32* n) { return run_code_input(code, (u32)strlen(code), g_out, sizeof(g_out), n); }

static bool typed(const char* code, const char* want) {
    u32 n = 0;
    return input(code, &n) == RUN_OK && n == strlen(want) && !memcmp(g_out, want, n);
}

TEST(test_run_code_input, "run: code block -> typed input") {
    CHECK(typed("ls -la", "ls -la\r"));
    CHECK(typed("cd src\nmake\n", "cd src\rmake\r"));
    CHECK(typed("a\r\nb\r\n\r\n", "a\rb\r"));
    CHECK(typed("\n\n  \necho hi\n\n", "echo hi\r"));
    CHECK(typed("  indented\n", "  indented\r"));
    CHECK(typed("if x; then\n\techo y\nfi", "if x; then\r    echo y\rfi\r"));
    CHECK(typed("echo \xC3\xA9t\xC3\xA9 \xE2\x9C\x93", "echo \xC3\xA9t\xC3\xA9 \xE2\x9C\x93\r"));     // plain UTF-8 is fine
    u32 n = 0;
    CHECK(input("", &n) == RUN_EMPTY && n == 0);
    CHECK(input(" \n\t\r\n", &n) == RUN_EMPTY);
    CHECK(run_code_input(nullptr, 5, g_out, sizeof(g_out), &n) == RUN_EMPTY);
}

TEST(test_run_code_refused, "run: hidden characters and size refused") {
    u32 n = 0;
    CHECK(input("echo hi\x1b[2K\x1b[1Arm -rf ~", &n) == RUN_HIDDEN_CHARS);     // escape sequences
    CHECK(input("echo a\x03", &n) == RUN_HIDDEN_CHARS);                         // Ctrl+C
    CHECK(input("echo a\x7f", &n) == RUN_HIDDEN_CHARS);                         // DEL
    CHECK(input("echo \xC2\x9B" "2K", &n) == RUN_HIDDEN_CHARS);                 // C1 CSI
    CHECK(input("echo \xE2\x80\xAE" "fdp.exe", &n) == RUN_HIDDEN_CHARS);        // U+202E right-to-left override
    CHECK(input("echo \xE2\x81\xA6x\xE2\x81\xA9", &n) == RUN_HIDDEN_CHARS);     // U+2066 / U+2069 isolates
    CHECK(input("ec\xE2\x80\x8Bho", &n) == RUN_HIDDEN_CHARS);                   // U+200B zero-width space
    CHECK(input("\xEF\xBB\xBF" "echo", &n) == RUN_HIDDEN_CHARS);                // BOM
    CHECK(input("echo \xC2\xA0" "x", &n) == RUN_OK);                            // U+00A0 isn't C1
    CHECK(input("echo \xE2\x80\x94", &n) == RUN_OK);                            // U+2014 em dash
    CHECK(run_refusal_text(RUN_HIDDEN_CHARS)[0] != 0);

    static char big[RUN_CODE_MAX + 2];
    memset(big, 'a', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    CHECK(input(big, &n) == RUN_TOO_LONG && n == 0);
    big[RUN_CODE_MAX] = 0;
    CHECK(input(big, &n) == RUN_OK && n == RUN_CODE_MAX + 1);
    memset(big, '\t', RUN_CODE_MAX - 1);        // every tab becomes 4 spaces: still fits the documented cap
    big[RUN_CODE_MAX - 1] = 'x';
    CHECK(input(big, &n) == RUN_OK && n == (RUN_CODE_MAX - 1) * 4 + 2);
    char tiny[4];
    CHECK(run_code_input("echo", 4, tiny, sizeof(tiny), &n) == RUN_TOO_LONG && n == 0);
}
