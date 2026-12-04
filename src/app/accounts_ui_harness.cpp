// Accounts manager: harness accounts (Claude Code / Codex / Antigravity): program status, config folder, and the
// vendor's own sign-in in a new console window with the account's environment. The app never reads that login.
#include "agent/proc.h"
#include "app/accounts_ui.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "core/vec.h"
#include "imgui.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace {
struct ExeCache {
    bool checked, found;
    char path[512];
};
}  // namespace

static ExeCache s_exe[HARNESS_COUNT];
static char s_signin_msg[256];
static bool s_signin_err;

void acct_harness_reset() {
    memset(s_exe, 0, sizeof(s_exe));
    s_signin_msg[0] = 0;
}

static const char* exe_base(u8 h) { return h == HARNESS_CLAUDE ? "claude" : h == HARNESS_CODEX ? "codex" : h == HARNESS_AGY ? "agy" : ""; }

bool acct_harness_exe(u8 harness, char* out, u32 cap) {
    if (harness == HARNESS_NONE || harness >= HARNESS_COUNT) return false;
    ExeCache* c = &s_exe[harness];
    if (!c->checked) {
        c->checked = true;
        static const char* const EXTS[] = { ".exe", ".cmd" };
        for (const char* ext : EXTS) {
            char name[32];
            snprintf(name, sizeof(name), "%s%s", exe_base(harness), ext);
            if ((c->found = proc_find_exe(name, nullptr, c->path, sizeof(c->path)))) break;
        }
    }
    if (c->found) str_copy(out, cap, c->path);
    return c->found;
}

const char* acct_harness_docs_url(u8 harness) {
    switch (harness) {
        case HARNESS_CLAUDE: return "https://docs.anthropic.com/en/docs/claude-code/setup";
        case HARNESS_CODEX: return "https://github.com/openai/codex";
        default: return "https://antigravity.google/";
    }
}

// The current environment with NAME replaced by NAME=value (UTF-16 block, double NUL).
static bool env_block_with(const char* name8, const char* value8, Vec<wchar_t>* out) {
    wchar_t name[64], value[1024];
    if (!wide_from_utf8(name, 64, name8) || !wide_from_utf8(value, 1024, value8)) return false;
    const size_t nlen = wcslen(name);
    wchar_t* env = GetEnvironmentStringsW();
    if (!env) return false;
    for (const wchar_t* p = env; *p; p += wcslen(p) + 1) {
        const size_t len = wcslen(p);
        if (len > nlen && p[nlen] == L'=' && !_wcsnicmp(p, name, nlen)) continue;
        vec_append(out, p, (u32)len + 1);
    }
    FreeEnvironmentStringsW(env);
    vec_append(out, name, (u32)nlen);
    vec_push(out, (wchar_t)L'=');
    vec_append(out, value, (u32)wcslen(value) + 1);
    return vec_push(out, (wchar_t)0);
}

// cmd /k "<program> [args]" in a new console, so the window stays open to show the result.
static bool launch_sign_in(const Account* a, char* err, u32 cap) {
    char exe[512];
    if (!acct_harness_exe(a->harness, exe, sizeof(exe))) {
        str_copy(err, cap, "The program isn't installed (not found on PATH).");
        return false;
    }
    char inner[700];
    snprintf(inner, sizeof(inner), "\"%s\"%s", exe, a->harness == HARNESS_CODEX ? " login" : "");
    wchar_t comspec[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH);
    if (!n || n >= MAX_PATH) wcscpy_s(comspec, L"cmd.exe");
    wchar_t inner_w[700], cmdline[1024], title[160], cwd[600];
    if (!wide_from_utf8(inner_w, 700, inner)) return false;
    swprintf_s(cmdline, L"\"%s\" /k \"%s\"", comspec, inner_w);
    char title8[160];
    snprintf(title8, sizeof(title8), "Sign in: %s (%s)", ui_account_kind_name(a->kind, a->harness), a->label);
    wide_from_utf8(title, 160, title8);

    Vec<wchar_t> env = {};
    char var[64], dir[512];
    const bool own_env = acct_harness_env(a, var, sizeof(var), dir, sizeof(dir));
    if (own_env && !env_block_with(var, dir, &env)) {
        vec_free(&env);
        str_copy(err, cap, "Couldn't build the environment.");
        return false;
    }
    const bool has_cwd = own_env && wide_from_utf8(cwd, 600, dir) > 0;
    STARTUPINFOW si = { sizeof(si) };
    si.lpTitle = title;
    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessW(nullptr, cmdline, nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT,
                                   own_env ? env.data : nullptr, has_cwd ? cwd : nullptr, &si, &pi);
    vec_free(&env);
    if (!ok) {
        snprintf(err, cap, "Couldn't start the console (error %lu).", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void acct_harness_draw(Account* a, f32 label_w) {
    ImGui::SeparatorText("Agent");
    char exe[512];
    const bool installed = acct_harness_exe(a->harness, exe, sizeof(exe));
    ui_row_label("Program", label_w);
    if (installed) {
        ImGui::TextUnformatted(exe);
    } else {
        ImGui::TextColored(ui_col_warn(), "Not installed");
        ImGui::SameLine();
        ImGui::TextLinkOpenURL("Install instructions", acct_harness_docs_url(a->harness));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Check again")) acct_harness_reset();

    ui_row_label("Config folder", label_w);
    if (a->config_dir[0]) {
        ImGui::TextUnformatted(a->config_dir);
        ImGui::SameLine();
        if (ImGui::SmallButton("Open")) ui_open_path(a->config_dir);
    } else {
        ImGui::TextDisabled("Antigravity's own (one login per Windows user)");
    }

    ImGui::Spacing();
    ui_row_indent(label_w);
    ImGui::BeginDisabled(!installed);
    if (ImGui::Button("Sign in…")) {
        s_signin_err = !launch_sign_in(a, s_signin_msg, sizeof(s_signin_msg));
        if (!s_signin_err) str_copy(s_signin_msg, sizeof(s_signin_msg), "Opened a console window for the sign-in.");
    }
    ImGui::EndDisabled();
    if (s_signin_msg[0]) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(s_signin_err ? ui_col_error() : ui_col_dim(), "%s", s_signin_msg);
    }
    ui_row_indent(label_w);
    ImGui::BeginGroup();
    if (a->harness == HARNESS_CLAUDE)
        ui_hint("Opens a console running Claude Code with this account's folder (CLAUDE_CONFIG_DIR). Type /login if it doesn't "
                "ask you to sign in, then /exit.");
    else if (a->harness == HARNESS_CODEX)
        ui_hint("Opens a console running \"codex login\" with this account's folder (CODEX_HOME).");
    else
        ui_hint("Opens a console running agy; sign in there. Antigravity keeps one login per Windows user, so this is your "
                "only Antigravity account.");
    ui_hint("The login is the vendor's own and stays with it: this app never reads, stores or forwards it.");
    ImGui::EndGroup();
}
