#pragma once
// Shells for terminal tabs (from sane-win-term's shell profiles): the built-ins present on this machine, in the
// order cmd, Windows PowerShell, PowerShell 7, Git Bash, WSL.
#include "core/types.h"

constexpr u32 SHELL_LIST_MAX = 8;
constexpr u32 SHELL_ID_MAX = 32;
constexpr u32 SHELL_NAME_MAX = 64;
constexpr u32 SHELL_CMDLINE_MAX = 1024;
constexpr u32 SHELL_ENV_MAX = 256;

enum ShellKind : u8 { SHK_CMD, SHK_POWERSHELL, SHK_PWSH, SHK_GIT_BASH, SHK_WSL };

struct ShellProfile {
    char id[SHELL_ID_MAX];              // "cmd", "powershell", "pwsh", "git-bash", "wsl"
    char name[SHELL_NAME_MAX];          // "Command Prompt", "Windows PowerShell", ...
    char cmdline[SHELL_CMDLINE_MAX];    // full command line
    char env[SHELL_ENV_MAX];            // extra environment lines ("NAME=value\n...")
    u8 kind;                            // ShellKind
};

struct ShellList {
    ShellProfile items[SHELL_LIST_MAX];
    u32 count;
};

// Detects the built-ins (file checks + registry; a few ms). `git_bash` = a bash.exe override ("" / null = detect).
void shells_build(ShellList* out, const char* git_bash);
// By id (case-insensitive); null when missing.
const ShellProfile* shells_find(const ShellList* list, const char* id);
// Git Bash when present, else PowerShell 7, Windows PowerShell, cmd (null only when the list is empty).
const ShellProfile* shells_default(const ShellList* list);

// The command line to start `p` in `dir` (UTF-8; dir may be empty): most shells just use the process start
// directory, WSL adds `--cd "<dir>"`. Returns false when it doesn't fit.
bool shell_command(const ShellProfile* p, const char* dir, char* out, u32 cap);

// `path` as one command-line token: wrapped in double quotes when it contains spaces / tabs and isn't quoted yet.
// Returns false when it doesn't fit.
bool shell_quote_path(const char* path, char* out, u32 cap);

// ---- launching (shell_launch.cpp) ----

// Environment extras for a terminal: the "NAME=value\n" lines of `base` (a shell's env, may be null), then the
// `extras` entries ("NAME=VALUE" each); a later entry replaces an earlier one with the same name (case-insensitive).
// Output: "NAME=value\n" lines. False (out = "") when an entry is malformed (no name, no '=', CR / LF inside) or the
// result doesn't fit.
bool shell_env_merge(const char* base, const char* const* extras, u32 extra_count, char* out, u32 cap);
// Start directory: `wanted` when it is an existing folder, else the user's profile folder (%USERPROFILE%), else "".
void shell_start_dir(const char* wanted, char* out, u32 cap);
// Command line running `exe` (+ " " + `args` when given): quoted when needed; .cmd / .bat files run through
// "%ComSpec% /c" (CreateProcess can't start them directly). False when it doesn't fit.
bool shell_program_cmdline(const char* exe, const char* args, char* out, u32 cap);

// Detection pieces (exposed for tests).
bool shell_find_git_bash(char* out, u32 cap);   // path of <Git>\bin\bash.exe
bool shell_find_pwsh(char* out, u32 cap);       // path of pwsh.exe (newest under %ProgramFiles%\PowerShell, or PATH)
