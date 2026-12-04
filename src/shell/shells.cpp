// Shells for terminal tabs: the built-ins present on this machine (sane-win-term's profiles without custom ones).
#include "shell/shells.h"
#include "core/str.h"
#include <string.h>

constexpr u32 PATH_MAX_UTF8 = 1024;

static bool has_space(const char* s) {
    for (; *s; ++s)
        if (*s == ' ' || *s == '\t') return true;
    return false;
}

bool shell_quote_path(const char* path, char* out, u32 cap) {
    if (!cap) return false;
    const u32 n = (u32)strlen(path);
    if (!has_space(path) || path[0] == '"') {
        if (n + 1 > cap) return false;
        memcpy(out, path, n + 1);
        return true;
    }
    if (n + 3 > cap) return false;
    out[0] = '"';
    memcpy(out + 1, path, n);
    out[n + 1] = '"';
    out[n + 2] = 0;
    return true;
}

// `exe` (quoted when needed) followed by `args`; false when it doesn't fit.
static bool make_cmdline(char* out, u32 cap, const char* exe, const char* args) {
    if (!shell_quote_path(exe, out, cap)) return false;
    if (args && args[0]) {
        const u32 len = (u32)strlen(out);
        const u32 need = len + 1 + (u32)strlen(args);
        if (need + 1 > cap) return false;
        str_append(out, cap, " ");
        str_append(out, cap, args);
    }
    return true;
}

static void add_builtin(ShellList* l, const char* id, const char* name, u8 kind, const char* exe, const char* args,
                        const char* env) {
    char cmd[SHELL_CMDLINE_MAX];
    if (!exe[0] || !path_is_file(exe) || !make_cmdline(cmd, sizeof(cmd), exe, args)) return;
    if (l->count >= SHELL_LIST_MAX) return;
    ShellProfile* p = &l->items[l->count++];
    memset(p, 0, sizeof(*p));
    str_copy(p->id, sizeof(p->id), id);
    str_copy(p->name, sizeof(p->name), name);
    str_copy(p->cmdline, sizeof(p->cmdline), cmd);
    str_copy(p->env, sizeof(p->env), env);
    p->kind = kind;
}

// CHERE_INVOKING keeps the start folder; MSYSTEM picks the environment that this Git for Windows ships (newer ones
// have only ucrt64, older ones mingw64): <git>\bin\bash.exe → <git>\<env>.
static void git_bash_env(const char* bash, char* out, u32 cap) {
    str_copy(out, cap, "CHERE_INVOKING=1");
    char root[PATH_MAX_UTF8];
    str_copy(root, sizeof(root), bash);
    for (u32 up = 0; up < 2; ++up) {
        char* sep = strrchr(root, '\\');
        if (!sep) return;
        *sep = 0;
    }
    static const char* const ENVS[][2] = { { "ucrt64", "UCRT64" }, { "mingw64", "MINGW64" }, { "clangarm64", "CLANGARM64" } };
    for (const auto& e : ENVS) {
        char dir[PATH_MAX_UTF8 + 16];
        str_copy(dir, sizeof(dir), root);
        str_append(dir, sizeof(dir), "\\");
        str_append(dir, sizeof(dir), e[0]);
        if (path_is_dir(dir)) {
            str_append(out, cap, "\nMSYSTEM=");
            str_append(out, cap, e[1]);
            return;
        }
    }
}

void shells_build(ShellList* out, const char* git_bash) {
    out->count = 0;
    char exe[PATH_MAX_UTF8];

    if (!str_expand_env(exe, sizeof(exe), "%ComSpec%") || !path_is_file(exe))
        str_expand_env(exe, sizeof(exe), "%SystemRoot%\\System32\\cmd.exe");
    add_builtin(out, "cmd", "Command Prompt", SHK_CMD, exe, nullptr, "");

    str_expand_env(exe, sizeof(exe), "%SystemRoot%\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
    add_builtin(out, "powershell", "Windows PowerShell", SHK_POWERSHELL, exe, "-NoLogo", "");

    if (shell_find_pwsh(exe, sizeof(exe))) add_builtin(out, "pwsh", "PowerShell 7", SHK_PWSH, exe, "-NoLogo", "");

    const bool bash = git_bash && git_bash[0] && path_is_file(git_bash) ? str_copy(exe, sizeof(exe), git_bash) > 0
                                                                        : shell_find_git_bash(exe, sizeof(exe));
    if (bash) {
        char env[SHELL_ENV_MAX];
        git_bash_env(exe, env, sizeof(env));
        add_builtin(out, "git-bash", "Git Bash", SHK_GIT_BASH, exe, "--login -i", env);
    }

    str_expand_env(exe, sizeof(exe), "%SystemRoot%\\System32\\wsl.exe");
    add_builtin(out, "wsl", "WSL", SHK_WSL, exe, nullptr, "");
}

const ShellProfile* shells_find(const ShellList* list, const char* id) {
    if (!id) return nullptr;
    for (u32 i = 0; i < list->count; ++i)
        if (str_ieq(list->items[i].id, id)) return &list->items[i];
    return nullptr;
}

const ShellProfile* shells_default(const ShellList* list) {
    static const char* const ORDER[] = { "git-bash", "pwsh", "powershell", "cmd" };
    for (const char* id : ORDER)
        if (const ShellProfile* p = shells_find(list, id)) return p;
    return list->count ? &list->items[0] : nullptr;
}

bool shell_command(const ShellProfile* p, const char* dir, char* out, u32 cap) {
    if (!cap) return false;
    out[0] = 0;
    const u32 n = (u32)strlen(p->cmdline);
    if (n + 1 > cap) return false;
    memcpy(out, p->cmdline, n + 1);
    if (p->kind != SHK_WSL || !dir || !dir[0]) return true;

    // ` --cd "<dir>"`: quotes can't occur in Windows paths (dropped); trailing backslashes are doubled so the closing
    // quote isn't escaped (CommandLineToArgvW rules).
    const u32 dir_len = (u32)strnlen(dir, PATH_MAX_UTF8 + 1);
    if (dir_len > PATH_MAX_UTF8) return false;
    char arg[PATH_MAX_UTF8 * 2 + 4];    // quote + dir + doubled trailing backslashes + quote + NUL
    u32 len = 0;
    arg[len++] = '"';
    for (u32 i = 0; i < dir_len; ++i)
        if (dir[i] != '"') arg[len++] = dir[i];
    u32 slashes = 0;
    while (slashes < len - 1 && arg[len - 1 - slashes] == '\\') ++slashes;
    for (u32 i = 0; i < slashes; ++i) arg[len++] = '\\';
    arg[len++] = '"';
    arg[len] = 0;
    if (n + 6 + len + 1 > cap) {
        out[0] = 0;
        return false;
    }
    str_append(out, cap, " --cd ");
    str_append(out, cap, arg);
    return true;
}
