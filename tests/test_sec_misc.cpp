// Security review, smaller items: cmd.exe argument quoting for .cmd / .bat MCP servers, instruction files that link
// out of the project.
#include "agent/fsutil.h"
#include "agent/proc.h"
#include "zc/str.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

// prompt_files.cpp
bool prompt_read_instruction_file(const char* root, const char* path, Vec<char>* out, bool* cut, u64* size);

TEST(test_sec_cmd_args, "sec: arguments for a .cmd / .bat line keep cmd.exe's operators as text") {
    struct Row {
        const char* arg;
        const char* want;   // null: refused
    };
    const Row rows[] = {
        { "plain", "plain" },
        { "a&calc", "\"a&calc\"" },
        { "x|y", "\"x|y\"" },
        { "<in", "\"<in\"" },
        { "a^b", "\"a^b\"" },
        { "(x)", "\"(x)\"" },
        { "has space", "\"has space\"" },
        { "C:\\dir with space\\", "\"C:\\dir with space\\\\\"" },
        { "", "\"\"" },
        { "%COMSPEC%", nullptr },
        { "!x!", nullptr },
        { "a\"&calc", nullptr },
        { "a\r\ncalc", nullptr },
    };
    for (const Row& r : rows) {
        Vec<char> cmd = {};
        const bool ok = cmdline_arg_cmd(&cmd, r.arg);
        if (!r.want) {
            CHECKF(!ok && !cmd.count, "\"%s\" should be refused", r.arg);
        } else {
            vec_push(&cmd, '\0');
            CHECKF(ok && cmd.data && !strcmp(cmd.data, r.want), "\"%s\" -> %s (want %s)", r.arg, cmd.data ? cmd.data : "", r.want);
        }
        vec_free(&cmd);
    }
}

TEST(test_sec_instruction_link, "sec: an instruction file linking out of the project isn't read into the prompt") {
    char tmp[PATH_CAP], base[PATH_CAP], root[PATH_CAP], outside[PATH_CAP], agents[PATH_CAP], claude[PATH_CAP], err[256];
    test_temp_path8("sec-instr", tmp, sizeof(tmp));
    path_resolve(nullptr, tmp, base, PATH_CAP);
    snprintf(root, PATH_CAP, "%s\\root", base);
    snprintf(outside, PATH_CAP, "%s\\secret.txt", base);
    snprintf(agents, PATH_CAP, "%s\\AGENTS.md", root);
    snprintf(claude, PATH_CAP, "%s\\CLAUDE.md", root);
    fs_mkdirs(root, err, sizeof(err));
    CHECK(fs_write_atomic(outside, "top secret\n", 11, err, sizeof(err)));
    Vec<char> text = {};
    bool cut;
    u64 size;
    // A plain file inside: read.
    CHECK(fs_write_atomic(claude, "be nice\n", 8, err, sizeof(err)));
    CHECK(prompt_read_instruction_file(root, claude, &text, &cut, &size) && text.count == 7);
    // Through a junction (no privilege needed): root\lnk -> base, so root\lnk\secret.txt is outside.
    char lnk[PATH_CAP], via[PATH_CAP];
    snprintf(lnk, PATH_CAP, "%s\\lnk", root);
    snprintf(via, PATH_CAP, "%s\\secret.txt", lnk);
    wchar_t cmd[3 * PATH_CAP], wlnk[PATH_CAP], wbase[PATH_CAP];
    wide_from_utf8_trunc(wlnk, PATH_CAP, lnk);
    wide_from_utf8_trunc(wbase, PATH_CAP, base);
    _snwprintf_s(cmd, ARRAY_COUNT(cmd), _TRUNCATE, L"cmd.exe /d /c mklink /J \"%s\" \"%s\" >nul", wlnk, wbase);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 15000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    if (path_is_dir(lnk)) {
        CHECK(!prompt_read_instruction_file(root, via, &text, &cut, &size));
        CHECK(!text.count);
    } else {
        printf("  (mklink /J failed: junction case skipped)\n");
    }
    // A file symlink out of the root (needs Developer Mode or the privilege: skipped otherwise).
    wchar_t wl[PATH_CAP], wt[PATH_CAP];
    wide_from_utf8_trunc(wl, PATH_CAP, agents);
    wide_from_utf8_trunc(wt, PATH_CAP, outside);
    if (!CreateSymbolicLinkW(wl, wt, SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        printf("  (can't create a file symlink: link case skipped)\n");
        vec_free(&text);
        return;
    }
    CHECK(!prompt_read_instruction_file(root, agents, &text, &cut, &size));
    CHECK(!text.count);
    vec_free(&text);
}
