// "Harness agents" window (View menu) and the per-harness status the accounts manager shows (app/harness_ui.h):
// detection runs in the background (acct/harness_detect.h), versions of the last agent start / last errors come
// from agent/harness.h. Nothing here reads a vendor login.
#include "acct/harness_auto.h"
#include "acct/harness_detect.h"
#include "agent/harness.h"
#include "app/app.h"
#include "app/harness_ui.h"
#include "app/palette.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "imgui.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static bool s_open;

bool harness_ui_status(u8 harness, HarnessUiStatus* out) {
    memset(out, 0, sizeof(*out));
    if (harness == HARNESS_NONE || harness >= HARNESS_COUNT) return false;
    static HarnessLaunch l;     // UI thread only; too big for the stack of every caller
    out->scanned = harness_detect_cached(harness, &l, app_wake);
    if (out->scanned) {
        out->installed = l.found;
        out->via_npx = l.via_npx;
        out->npx_cache = l.npx_cache;
        str_copy(out->command, sizeof(out->command), l.cmdline);
        str_copy(out->vendor_exe, sizeof(out->vendor_exe), l.vendor_exe);
        str_copy(out->vendor_version, sizeof(out->vendor_version), l.vendor_version);
        str_copy(out->note, sizeof(out->note), l.note);
        str_copy(out->install_hint, sizeof(out->install_hint), l.install_hint);
        str_copy(out->install_url, sizeof(out->install_url), l.install_url);
    }
    HarnessRunInfo ri;
    harness_run_info(harness, &ri);
    if (ri.agent_name[0]) snprintf(out->agent_version, sizeof(out->agent_version), "%s %s", ri.agent_name, ri.agent_version);
    str_copy(out->last_error, sizeof(out->last_error), ri.last_error);
    return out->scanned;
}

void harness_ui_rescan() { harness_detect_reset(); }

void harness_ui_open() {
    s_open = true;
    ImGui::SetWindowFocus("Harness agents");
}

COMMAND(cmd_harness_agents, "View", "Harness agents\xE2\x80\xA6", nullptr, "claude code codex antigravity acp install") { harness_ui_open(); }

APP_HOOK(harness_ui_menu, HOOK_MENU) {
    if (!ImGui::BeginMenu("View")) return;
    MENU_COMMAND(cmd_harness_agents);
    ImGui::Separator();
    ImGui::EndMenu();
}

static void draw_harness(u8 h, f32 label_w) {
    HarnessUiStatus st;
    const bool scanned = harness_ui_status(h, &st);
    ImGui::SeparatorText(harness_name(h));
    ui_row_label("Status", label_w);
    if (!scanned) ImGui::TextDisabled("Looking…");
    else if (!st.installed) ImGui::TextColored(ui_col_warn(), "Not set up");
    else if (st.via_npx) ImGui::TextColored(ui_col_ok(), "Ready (adapter through npx, downloaded on first use)");
    else if (st.npx_cache) ImGui::TextColored(ui_col_ok(), "Ready (adapter from npx's cache, kept up to date by npx)");
    else ImGui::TextColored(ui_col_ok(), "Ready");
    if (scanned && st.installed) {
        ui_row_label("Command", label_w);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(st.command);
        ImGui::PopTextWrapPos();
    }
    if (scanned) {
        const char* prog = h == HARNESS_CLAUDE ? "claude" : h == HARNESS_CODEX ? "codex" : "agy";
        ui_row_label(prog, label_w);
        if (st.vendor_exe[0]) ImGui::Text("%s%s%s", st.vendor_exe, st.vendor_version[0] ? "  ·  " : "", st.vendor_version);
        else ImGui::TextDisabled("not found on PATH");
    }
    if (st.agent_version[0]) {
        ui_row_label("Agent", label_w);
        ImGui::TextUnformatted(st.agent_version);
    }
    if (st.note[0]) {
        ui_row_indent(label_w);
        ImGui::BeginGroup();
        ui_hint(st.note);
        ImGui::EndGroup();
    }
    if (scanned && !st.installed) {
        ui_row_indent(label_w);
        ImGui::BeginGroup();
        ui_colored_wrapped(ui_col_warn(), st.install_hint);
        if (st.install_url[0]) ImGui::TextLinkOpenURL("Install page", st.install_url);
        ImGui::EndGroup();
    }
    if (st.last_error[0]) {
        ui_row_label("Last error", label_w);
        ImGui::BeginGroup();
        ui_colored_wrapped(ui_col_error(), st.last_error);
        ImGui::EndGroup();
    }
    ui_row_label("Accounts", label_w);
    ImGui::BeginGroup();
    u32 n = 0;
    for (u32 i = 0; i < g_accounts.rows.count; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        if (a->kind != ACCT_HARNESS || a->harness != h) continue;
        ui_chip(a->color);
        ImGui::SameLine();
        ImGui::TextUnformatted(a->label[0] ? a->label : "(unnamed)");
        ImGui::SameLine();
        if (a->flags & AF_VENDOR_LOGIN) ImGui::TextDisabled("your normal login");
        else if (a->config_dir[0]) ImGui::TextDisabled("%s", a->config_dir);
        else ImGui::NewLine();
        char login[400];
        const u8 st = harness_ui_login_text(a, 5 * 60000, login, sizeof(login));
        ImGui::Indent(ImGui::GetFrameHeight());
        ImGui::PushTextWrapPos(0.0f);
        if (st == HLOGIN_SIGNED_IN) ImGui::TextColored(ui_col_ok(), "%s", login);
        else if (st == HLOGIN_SIGNED_OUT) ImGui::TextColored(ui_col_warn(), "%s", login);
        else ImGui::TextDisabled("%s", login);
        ImGui::PopTextWrapPos();
        ImGui::Unindent(ImGui::GetFrameHeight());
        ++n;
    }
    if (!n) ImGui::TextDisabled("none (File → Accounts… → Add → Harness agent)");
    ImGui::EndGroup();
}

APP_HOOK(harness_ui_frame, HOOK_FRAME) {
    static bool s_started;
    if (!s_started) {           // dev: ADE_OPEN=harness opens the window (scripted screenshots)
        s_started = true;
        char v[32];
        const DWORD n = GetEnvironmentVariableA("ADE_OPEN", v, sizeof(v));
        if (n && n < sizeof(v) && !strcmp(v, "harness")) s_open = true;
    }
    if (!s_open) return;
    ui_next_window_size(46, 34);
    if (!ui_begin_dialog("Harness agents", &s_open, ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    ui_hint("Claude Code, Codex and Antigravity run unmodified over the Agent Client Protocol: the account with your normal "
            "login uses the CLI's own default settings, further accounts get their own login folder. This app never reads, "
            "stores or forwards their logins.");
    if (ImGui::Button("Check again")) harness_ui_rescan();
    ImGui::SameLine();
    const bool scanning = harness_ui_scanning();
    ImGui::BeginDisabled(scanning);
    if (ImGui::Button(scanning ? "Scanning…###scan" : "Scan for agents###scan")) harness_ui_scan();
    ImGui::EndDisabled();
    ui_item_tooltip("Adds an account that uses your normal login for each installed agent that has none.");
    if (harness_ui_scan_message()[0]) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", harness_ui_scan_message());
    }
    const f32 label_w = ImGui::GetFontSize() * 7.0f;
    for (u8 h = HARNESS_CLAUDE; h < HARNESS_COUNT; ++h) draw_harness(h, label_w);
    ImGui::End();
}
