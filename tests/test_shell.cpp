#include "zc/str.h"
#include "shell/shells.h"
#include "test.h"
#include <stdio.h>
#include <string.h>

static bool ends_with_ci(const char* s, const char* suffix) {
    const size_t n = strlen(s), m = strlen(suffix);
    return n >= m && str_ieq(s + n - m, suffix);
}

static i32 index_of(const ShellList* l, const char* id) {
    const ShellProfile* p = shells_find(l, id);
    return p ? (i32)(p - l->items) : -1;
}

static ShellList s_list;

TEST(test_shell_builtins, "shell: built-in shells on this machine") {
    shells_build(&s_list, nullptr);
    if (g_verbose)
        for (u32 i = 0; i < s_list.count; ++i) printf("    %-12s %s\n", s_list.items[i].id, s_list.items[i].cmdline);

    const ShellProfile* cmd = shells_find(&s_list, "cmd");
    CHECK(cmd && cmd->kind == SHK_CMD);
    if (cmd) CHECKF(ends_with_ci(cmd->cmdline, "cmd.exe"), "cmd '%s'", cmd->cmdline);
    CHECK(index_of(&s_list, "cmd") == 0);

    const ShellProfile* ps = shells_find(&s_list, "POWERSHELL");
    CHECK(ps && ps->kind == SHK_POWERSHELL);
    if (ps) CHECKF(ends_with_ci(ps->cmdline, "\\powershell.exe -NoLogo"), "ps '%s'", ps->cmdline);

    // Git Bash wherever it's installed in a standard place (on the dev machine: C:\Program Files\Git).
    char bash[1024], probe[1024];
    const bool found = shell_find_git_bash(bash, sizeof(bash));
    str_expand_env(probe, sizeof(probe), "%ProgramFiles%\\Git\\bin\\bash.exe");
    if (path_is_file(probe)) CHECK(found);
    const ShellProfile* gb = shells_find(&s_list, "git-bash");
    CHECK(found == (gb != nullptr));
    if (gb) {
        CHECK(path_is_file(bash) && ends_with_ci(bash, "\\bin\\bash.exe"));
        CHECK(strstr(gb->env, "CHERE_INVOKING=1") != nullptr);
        char probe_env[1100];
        str_copy(probe_env, sizeof(probe_env), bash);
        *strrchr(probe_env, '\\') = 0;
        *strrchr(probe_env, '\\') = 0;
        str_append(probe_env, sizeof(probe_env), "\\ucrt64");
        const bool ucrt = path_is_dir(probe_env);
        CHECKF(strstr(gb->env, ucrt ? "MSYSTEM=UCRT64" : "MSYSTEM=") != nullptr, "env '%s'", gb->env);
        CHECKF(ends_with_ci(gb->cmdline, "bash.exe\" --login -i") || ends_with_ci(gb->cmdline, "bash.exe --login -i"),
               "bash '%s'", gb->cmdline);
        if (strchr(bash, ' ')) CHECK(gb->cmdline[0] == '"');
        CHECK(shells_default(&s_list) == gb);
    } else {
        CHECK(shells_default(&s_list) != nullptr);
    }

    char pwsh[1024];
    const bool has_pwsh = shell_find_pwsh(pwsh, sizeof(pwsh));
    CHECK(has_pwsh == (shells_find(&s_list, "pwsh") != nullptr));
    if (has_pwsh) CHECK(path_is_file(pwsh) && ends_with_ci(pwsh, "pwsh.exe"));

    char wsl[1024];
    str_expand_env(wsl, sizeof(wsl), "%SystemRoot%\\System32\\wsl.exe");
    CHECK(path_is_file(wsl) == (shells_find(&s_list, "wsl") != nullptr));

    const char* order[] = { "cmd", "powershell", "pwsh", "git-bash", "wsl" };
    i32 last = -1;
    for (u32 i = 0; i < ARRAY_COUNT(order); ++i) {
        const i32 at = index_of(&s_list, order[i]);
        if (at < 0) continue;
        CHECKF(at == last + 1, "%s at %d", order[i], at);
        last = at;
    }
    CHECK((u32)(last + 1) == s_list.count);
    CHECK(!shells_find(&s_list, nullptr) && !shells_find(&s_list, "custom:x"));

    // Override path: used when it exists, ignored (detection) when it doesn't.
    char cmd_exe[1024];
    str_expand_env(cmd_exe, sizeof(cmd_exe), "%SystemRoot%\\System32\\cmd.exe");
    shells_build(&s_list, cmd_exe);
    gb = shells_find(&s_list, "git-bash");
    CHECK(gb && strstr(gb->cmdline, "cmd.exe --login -i"));
    shells_build(&s_list, "Z:\\no\\such\\bash.exe");
    CHECK(found == (shells_find(&s_list, "git-bash") != nullptr));

    ShellList empty;
    empty.count = 0;
    CHECK(shells_default(&empty) == nullptr);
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

TEST(test_shell_start_dir, "shell: terminal start directory") {
    char home[1024], out[1024];
    CHECK(str_expand_env(home, sizeof(home), "%USERPROFILE%") && path_is_dir(home));
    wchar_t tw[260];
    char tmp[1024];
    test_temp_path(L"", tw, 260);
    utf8_from_wide_trunc(tmp, sizeof(tmp), tw);
    shell_start_dir(tmp, out, sizeof(out));
    CHECKF(!strcmp(out, tmp), "got '%s'", out);
    shell_start_dir("Z:\\no\\such\\dir-xyz", out, sizeof(out));
    CHECKF(!strcmp(out, home), "got '%s'", out);
    shell_start_dir(nullptr, out, sizeof(out));
    CHECK(!strcmp(out, home));
    shell_start_dir("", out, sizeof(out));
    CHECK(!strcmp(out, home));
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

TEST(test_shell_command, "shell: command lines and quoting") {
    char out[256];
    CHECK(shell_quote_path("C:\\Windows\\System32\\cmd.exe", out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\cmd.exe"));
    CHECK(shell_quote_path("C:\\Program Files\\Git\\bin\\bash.exe", out, sizeof(out)));
    CHECK(!strcmp(out, "\"C:\\Program Files\\Git\\bin\\bash.exe\""));
    CHECK(shell_quote_path("\"C:\\a b\\x.exe\"", out, sizeof(out)) && !strcmp(out, "\"C:\\a b\\x.exe\""));
    CHECK(!shell_quote_path("C:\\a b", out, 8));
    CHECK(shell_quote_path("C:\\a b", out, 9) && !strcmp(out, "\"C:\\a b\""));

    ShellProfile wsl = {};
    str_copy(wsl.cmdline, sizeof(wsl.cmdline), "C:\\Windows\\System32\\wsl.exe");
    wsl.kind = SHK_WSL;
    CHECK(shell_command(&wsl, "", out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\wsl.exe"));
    CHECK(shell_command(&wsl, nullptr, out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\wsl.exe"));
    CHECK(shell_command(&wsl, "C:\\My Dir", out, sizeof(out)));
    CHECKF(!strcmp(out, "C:\\Windows\\System32\\wsl.exe --cd \"C:\\My Dir\""), "got '%s'", out);
    CHECK(shell_command(&wsl, "C:\\", out, sizeof(out)));
    CHECKF(!strcmp(out, "C:\\Windows\\System32\\wsl.exe --cd \"C:\\\\\""), "got '%s'", out);
    CHECK(shell_command(&wsl, "K:\\\xC3\xA9t\xC3\xA9\\x\"y", out, sizeof(out)));
    CHECKF(!strcmp(out, "C:\\Windows\\System32\\wsl.exe --cd \"K:\\\xC3\xA9t\xC3\xA9\\xy\""), "got '%s'", out);
    CHECK(!shell_command(&wsl, "C:\\My Dir", out, 40));

    ShellProfile cmd = {};
    str_copy(cmd.cmdline, sizeof(cmd.cmdline), "C:\\Windows\\System32\\cmd.exe");
    cmd.kind = SHK_CMD;
    CHECK(shell_command(&cmd, "C:\\My Dir", out, sizeof(out)) && !strcmp(out, "C:\\Windows\\System32\\cmd.exe"));
    CHECK(!shell_command(&cmd, "", out, 10));
}
