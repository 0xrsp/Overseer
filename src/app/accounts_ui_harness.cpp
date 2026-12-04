// Accounts manager: harness accounts (Claude Code / Codex / Antigravity): program status, login status (the
// vendor's own status command), config folder, and the vendor's own sign-in in a terminal tab with the account's
// environment. A vendor-login account (AF_VENDOR_LOGIN) uses the CLI's default login in place: no folder, no
// environment. The app never reads that login.
#include "agent/proc.h"
#include "acct/harness_auto.h"
#include "acct/harness_detect.h"
#include "app/accounts_ui.h"
#include "app/harness_ui.h"
#include "app/terminal.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "llm/transcript.h"
#include "shell/shells.h"
#include "imgui.h"
#include <stdio.h>
#include <string.h>

namespace {
struct ExeCache {
    bool checked, found;
    char path[512];
};
}  // namespace

constexpr u32 SIGNIN_POLL_MS = 5000;            // re-check the login this often after "Sign in…" …
constexpr u64 SIGNIN_POLL_FOR_MS = 10 * 60000;  // … for this long
constexpr u32 LOGIN_MAX_AGE_MS = 5 * 60000;

static ExeCache s_exe[HARNESS_COUNT];
static char s_signin_msg[256];
static bool s_signin_err;
static u64 s_signin_ms;                         // when "Sign in…" opened the tab (0 = not this selection)

void acct_harness_reset() {
    memset(s_exe, 0, sizeof(s_exe));
    s_signin_msg[0] = 0;
    s_signin_ms = 0;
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

// The vendor's login ("claude auth login", "codex login"; agy interactively) in a terminal tab with the account's
// environment (CLAUDE_CONFIG_DIR / CODEX_HOME), started in its config folder. A vendor-login account gets no
// environment, so the sign-in is the user's normal CLI login. The tab stays after the program ends so the result
// can be read.
static bool launch_sign_in(const Account* a, char* err, u32 cap) {
    char exe[512];
    if (!acct_harness_exe(a->harness, exe, sizeof(exe))) {
        str_copy(err, cap, "The program isn't installed (not found on PATH).");
        return false;
    }
    char cmdline[1200];
    const char* args = a->harness == HARNESS_CLAUDE ? "auth login" : a->harness == HARNESS_CODEX ? "login" : nullptr;
    if (!shell_program_cmdline(exe, args, cmdline, sizeof(cmdline))) {
        str_copy(err, cap, "The program path is too long.");
        return false;
    }
    char var[64], dir[512], entry[600], title[160];
    const bool own_env = acct_harness_env(a, var, sizeof(var), dir, sizeof(dir));
    const char* env[1] = { entry };
    if (own_env) snprintf(entry, sizeof(entry), "%s=%s", var, dir);
    snprintf(title, sizeof(title), "Sign in: %s (%s)", ui_account_kind_name(a->kind, a->harness), a->label);
    TermOpen o = {};
    o.title = title;
    o.cmdline = cmdline;
    o.cwd = own_env ? dir : nullptr;
    o.env = env;
    o.env_count = own_env ? 1 : 0;
    if (!terminal_open(&o)) {
        str_copy(err, cap, "Couldn't open a terminal tab.");
        return false;
    }
    return true;
}

static void draw_login_row(const Account* a, f32 label_w) {
    ui_row_label("Login", label_w);
    const bool polling = s_signin_ms && tr_now_ms() - s_signin_ms < SIGNIN_POLL_FOR_MS;
    char line[400];
    const u8 st = harness_ui_login_text(a, polling ? SIGNIN_POLL_MS : LOGIN_MAX_AGE_MS, line, sizeof(line));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 5.0f);
    if (st == HLOGIN_SIGNED_IN) ImGui::TextColored(ui_col_ok(), "%s", line);
    else if (st == HLOGIN_SIGNED_OUT) ImGui::TextColored(ui_col_warn(), "%s", line);
    else ImGui::TextDisabled("%s", line);
    ImGui::PopTextWrapPos();
    if (a->harness != HARNESS_AGY) {
        ImGui::SameLine();
        ImGui::BeginDisabled(st == HLOGIN_CHECKING);
        if (ImGui::SmallButton("Check")) harness_login_forget(a->id);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Runs \"%s\" (the vendor's own status command).", a->harness == HARNESS_CLAUDE ? "claude auth status" : "codex login status");
    }
}

void acct_harness_draw(Account* a, f32 label_w) {
    const bool vendor = a->flags & AF_VENDOR_LOGIN;
    const char* name = harness_name(a->harness);
    ImGui::SeparatorText("Agent");
    if (vendor) {
        ui_row_indent(label_w);
        ImGui::BeginGroup();
        char msg[160];
        snprintf(msg, sizeof(msg), "Uses your normal %s login (the same as in your terminal).", name);
        ImGui::TextUnformatted(msg);
        ImGui::EndGroup();
    }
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
    if (ImGui::SmallButton("Check again")) {
        acct_harness_reset();
        harness_login_forget(a->id);
    }

    draw_login_row(a, label_w);

    ui_row_label("Config folder", label_w);
    if (vendor && a->harness != HARNESS_AGY) {
        ImGui::TextDisabled("%s's default (not managed by this app)", name);
    } else if (a->config_dir[0]) {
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
        if (!s_signin_err) {
            str_copy(s_signin_msg, sizeof(s_signin_msg), "Opened a terminal tab for the sign-in.");
            s_signin_ms = tr_now_ms();
        }
    }
    ImGui::EndDisabled();
    if (s_signin_msg[0]) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(s_signin_err ? ui_col_error() : ui_col_dim(), "%s", s_signin_msg);
    }
    ui_row_indent(label_w);
    ImGui::BeginGroup();
    if (vendor && a->harness == HARNESS_CLAUDE)
        ui_hint("Opens a terminal tab running \"claude auth login\" with your normal Claude Code settings, so it signs in the "
                "Claude Code you use in your terminal.");
    else if (vendor && a->harness == HARNESS_CODEX)
        ui_hint("Opens a terminal tab running \"codex login\" with your normal Codex settings, so it signs in the Codex you use "
                "in your terminal.");
    else if (a->harness == HARNESS_CLAUDE)
        ui_hint("Opens a terminal tab running \"claude auth login\" with this account's folder (CLAUDE_CONFIG_DIR).");
    else if (a->harness == HARNESS_CODEX)
        ui_hint("Opens a terminal tab running \"codex login\" with this account's folder (CODEX_HOME).");
    else
        ui_hint("Opens a terminal tab running agy; sign in there. Antigravity keeps one login per Windows user, so this is your "
                "only Antigravity account.");
    ui_hint("The login is the vendor's own and stays with it: this app never reads, stores or forwards it.");
    ImGui::EndGroup();
}
