// Accounts manager window (File > Accounts…): accounts grouped by provider on the left, the selected account's
// details (or the Add form) on the right, removal with confirmation.
#include "app/accounts_ui.h"
#include "acct/chatgpt.h"
#include "acct/plan_usage.h"
#include "agent/harness.h"
#include "acct/usage.h"
#include "acct/harness_auto.h"
#include "acct/harness_detect.h"
#include "app/app.h"
#include "app/harness_ui.h"
#include "app/model_catalog.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "app/windows.h"
#include "zc/str.h"
#include "imgui.h"
#include "net/url.h"
#include "project/paths.h"
#include <windows.h>
#include <shellapi.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool s_open, s_focus_next, s_popup_was_open;
static u32 s_sel;                       // selected account id; 0 = Add form
static AcctAddForm s_add;
static u32 s_remove_id;                 // confirmation pending for this account
static bool s_remove_dir;               // also delete the harness config folder
static char s_status[256];

static const u8 GROUPS[] = { PROV_ANTHROPIC, PROV_OPENAI, PROV_GOOGLE, PROV_COMPAT, PROV_HARNESS };

f32 acct_ui_label_w() { return floorf(ImGui::GetFontSize() * 8.0f); }

void acct_ui_base_url_warning(const char* url, f32 label_w) {
    if (!url_plain_http_remote(url)) return;
    ui_row_indent(label_w);
    ui_colored_wrapped(ui_col_warn(), "Plain http:// to another machine: the API key and every request travel unencrypted. "
                                      "Use https:// unless this is a trusted local network.");
}

void acct_ui_changed() {
    state_accounts_changed();
    app_wake();
}

static void select_account(u32 id) {
    if (id == s_sel) return;
    s_sel = id;
    s_status[0] = 0;
    acct_detail_reset();
    acct_harness_reset();
    if (!id) acct_add_form_reset(&s_add, s_add.choice);
}

void accounts_ui_open_at(u32 account_id) {
    s_open = true;
    s_focus_next = true;
    s_sel = ~0u;                        // force select_account() to reset
    select_account(acct_find((const AcctTable*)&g_accounts, account_id) ? account_id : 0);
}

void accounts_ui_open() {
    const Account* first = g_accounts.rows.count ? &g_accounts.rows.data[0] : nullptr;
    accounts_ui_open_at(s_open ? s_sel : first ? first->id : 0);
}

void accounts_ui_open_add(u8 choice) {
    accounts_ui_open_at(0);
    acct_add_form_reset(&s_add, choice);
}

bool accounts_ui_is_open() { return s_open; }

void accounts_ui_ask_remove(u32 account_id) {
    s_remove_id = account_id;
    s_remove_dir = false;
}

// ---- removal ---------------------------------------------------------------------------------------------

bool acct_delete_harness_dir(const char* dir, char* err, u32 cap) {
    if (!dir || !dir[0]) {
        str_copy(err, cap, "Unknown folder.");
        return false;
    }
    if (!acct_harness_dir_is_ours(dir)) {       // only <data dir>\harness\<id>; never a vendor's default folder
        str_copy(err, cap, "The folder isn't one of ours; delete it by hand if you want.");
        return false;
    }
    if (!path_is_dir(dir)) return true;
    wchar_t from[PATH_CAP + 2] = {};
    if (!wide_from_utf8_trunc(from, PATH_CAP, dir)) return false;
    from[wcslen(from) + 1] = 0;         // double NUL
    SHFILEOPSTRUCTW op = {};
    op.hwnd = (HWND)app_hwnd();
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    if (SHFileOperationW(&op) || op.fAnyOperationsAborted) {
        str_copy(err, cap, "Couldn't delete the config folder (is the agent still running?).");
        return false;
    }
    return true;
}

// ChatGPT accounts are signed out at OpenAI (refresh token revoked) before the row and its secret go: the
// revocation is blocking, so it runs on a thread and the removal finishes in a frame hook when it is done.
static volatile LONG s_signout_done;
static u32 s_signout_id;

static DWORD WINAPI signout_thread(void* p) {
    char msg[256];
    chatgpt_sign_out((u32)(uintptr_t)p, msg, sizeof(msg));
    InterlockedExchange(&s_signout_done, 1);
    app_wake();
    return 0;
}

static void remove_account_now(u32 id, bool delete_dir);

static void remove_account(u32 id, bool delete_dir) {
    Account* a = acct_find(&g_accounts, id);
    if (!a) return;
    if (a->kind == ACCT_CHATGPT && !s_signout_id) {
        a->flags |= AF_DISABLED;        // unusable while signing out
        s_signout_id = id;
        InterlockedExchange(&s_signout_done, 0);
        HANDLE t = CreateThread(nullptr, 0, signout_thread, (void*)(uintptr_t)id, 0, nullptr);
        if (t) {
            CloseHandle(t);
            str_copy(s_status, sizeof(s_status), "Signing out of ChatGPT…");
            return;
        }
        s_signout_id = 0;               // no thread: remove without revoking
    }
    remove_account_now(id, delete_dir);
}

APP_HOOK(accounts_signout_frame, HOOK_FRAME) {
    if (s_signout_id && InterlockedCompareExchange(&s_signout_done, 0, 0)) {
        const u32 id = s_signout_id;
        s_signout_id = 0;
        remove_account_now(id, false);
    }
}

static void remove_account_now(u32 id, bool delete_dir) {
    Account* a = acct_find(&g_accounts, id);
    if (!a) return;
    s_status[0] = 0;
    char dir[sizeof(a->config_dir)];
    const bool harness_dir = acct_owned_harness_dir(a, dir, sizeof(dir));  // false for vendor-login accounts
    catalog_forget(id);
    plan_usage_forget(id);
    if (a->kind == ACCT_HARNESS) {
        harness_options_forget(id);
        harness_login_forget(id);
    }
    acct_remove(&g_accounts, id);
    if (harness_dir && delete_dir) acct_delete_harness_dir(dir, s_status, sizeof(s_status));
    if (g_config.default_account == id) {
        g_config.default_account = 0;
        state_config_changed();
    }
    bool projects = false;
    for (u32 i = 0; i < g_projects.rows.count; ++i)
        if (g_projects.rows.data[i].default_account == id) {
            g_projects.rows.data[i].default_account = 0;
            projects = true;
        }
    if (projects) state_projects_changed();
    acct_ui_changed();
    const char* keep = s_status[0] ? s_status : nullptr;
    char msg[256];
    if (keep) str_copy(msg, sizeof(msg), keep);
    select_account(g_accounts.rows.count ? g_accounts.rows.data[0].id : 0);
    if (keep) str_copy(s_status, sizeof(s_status), msg);
}

static void draw_remove_popup() {
    if (s_remove_id && !ImGui::IsPopupOpen("Remove account?")) ImGui::OpenPopup("Remove account?");
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30.0f, 0.0f));
    if (!ImGui::BeginPopupModal("Remove account?", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize)) return;
    const Account* a = acct_find((const AcctTable*)&g_accounts, s_remove_id);
    if (!a) {
        s_remove_id = 0;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    char msg[256];
    snprintf(msg, sizeof(msg), "Remove \"%s\"?", a->label[0] ? a->label : "(unnamed)");
    ImGui::TextUnformatted(msg);
    ImGui::Spacing();
    if (a->kind == ACCT_API_KEY) ui_hint("Its API key is deleted from Windows Credential Manager. Usage history stays.");
    char owned[sizeof(a->config_dir)];
    if (a->kind == ACCT_HARNESS && (a->flags & AF_VENDOR_LOGIN)) {
        char hint[300];
        snprintf(hint, sizeof(hint), "Only the entry goes: your normal %s login and settings aren't touched and stay signed in "
                 "in your terminal. \"Scan for agents\" adds it back.", harness_name(a->harness));
        ui_hint(hint);
    } else if (acct_owned_harness_dir(a, owned, sizeof(owned))) {
        ui_checkbox("Also delete its config folder", &s_remove_dir);
        ImGui::Indent(ImGui::GetFrameHeightWithSpacing());
        char hint[700];
        snprintf(hint, sizeof(hint), "%s\nIt holds the %s login and settings. Deleted folders go to the Recycle Bin.", a->config_dir,
                 ui_account_kind_name(a->kind, a->harness));
        ui_hint(hint);
        ImGui::Unindent(ImGui::GetFrameHeightWithSpacing());
    } else if (a->kind == ACCT_HARNESS) {
        ui_hint("Antigravity keeps its login per Windows user, outside this app: it stays signed in. Sign out in Antigravity "
                "if you want to.");
    }
    ImGui::Spacing();
    if (ui_danger_button("Remove")) {
        remove_account(s_remove_id, s_remove_dir && !(a->flags & AF_VENDOR_LOGIN));
        s_remove_id = 0;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        s_remove_id = 0;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---- list ------------------------------------------------------------------------------------------------

// Two-line row: chip + label (+ "default"), then kind · last used · usage today. The content is inset so the
// selection fill has room around it.
static void draw_row(const Account* a) {
    const f32 lh = ImGui::GetTextLineHeight();
    const ImGuiStyle& st = ImGui::GetStyle();
    const ImVec2 row = ImGui::GetCursorScreenPos();
    const f32 pad_x = floorf(ImGui::GetFontSize() * 0.5f), pad_y = floorf(ImGui::GetFontSize() * 0.3f);
    const ImVec2 p(row.x + pad_x, row.y + pad_y);
    const f32 w = ImGui::GetContentRegionAvail().x - pad_x * 2.0f;
    ImGui::PushID((int)a->id);
    if (ui_selectable("##row", s_sel == a->id, 0, ImVec2(0.0f, lh * 2.0f + pad_y * 2.0f))) select_account(a->id);
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 chip = floorf(lh * 0.72f), dy = floorf((lh - chip) * 0.5f), gap = st.ItemInnerSpacing.x;
    dl->AddRectFilled(ImVec2(p.x, p.y + dy), ImVec2(p.x + chip, p.y + dy + chip), a->color ? a->color : ui_chip_preset(9), floorf(chip * 0.25f));
    const f32 x = p.x + chip + gap;
    f32 right = p.x + w;
    if (a->id == g_config.default_account) {
        const char* d = "default";
        right -= ImGui::CalcTextSize(d).x;
        dl->AddText(ImVec2(right, p.y), ImGui::GetColorU32(g_pal.primary), d);
        right -= gap;
    }
    const char* label = a->label[0] ? a->label : "(unnamed)";
    const ImVec4 clip(x, p.y, right, p.y + lh);
    const bool disabled = a->flags & AF_DISABLED;
    dl->AddText(nullptr, 0.0f, ImVec2(x, p.y), ImGui::GetColorU32(disabled ? ui_col_dim() : ImGui::GetStyleColorVec4(ImGuiCol_Text)), label,
                nullptr, 0.0f, &clip);
    char used[48], line[160], usage[96];
    ui_time_ago(a->last_used_ms, used, sizeof(used));
    sessui_account_usage(a, usage, sizeof(usage));      // "5h 42% · week 18% · resets 14:30" / "today 1.2M tok · $3.40"
    if (usage[0]) {
        str_copy(line, sizeof(line), usage);
    } else {
        snprintf(line, sizeof(line), "%s%s · used %s", (a->flags & AF_VENDOR_LOGIN) ? "Your normal login" : ui_account_kind_name(a->kind, a->harness),
                 disabled ? " (hidden)" : "", used);
    }
    const ImVec4 clip2(x, p.y + lh, p.x + w, p.y + lh * 2.0f);
    dl->AddText(nullptr, 0.0f, ImVec2(x, p.y + lh), ImGui::GetColorU32(ui_col_dim()), line, nullptr, 0.0f, &clip2);
}

static void draw_list() {
    sessui_usage_demo();
    for (u8 g : GROUPS) {
        u32 ids[256];
        const u32 n = acct_by_provider(&g_accounts, g, ids, ARRAY_COUNT(ids));
        if (!n) continue;
        ImGui::SeparatorText(ui_provider_name(g));
        for (u32 i = 0; i < n && i < ARRAY_COUNT(ids); ++i)
            if (const Account* a = acct_find((const AcctTable*)&g_accounts, ids[i])) draw_row(a);
    }
    // Accounts of providers outside the groups (shouldn't happen; keeps them reachable).
    bool other = false;
    for (u32 i = 0; i < g_accounts.rows.count; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        bool known = false;
        for (u8 g : GROUPS) known |= a->provider == g;
        if (known) continue;
        if (!other) ImGui::SeparatorText("Other");
        other = true;
        draw_row(a);
    }
    if (!g_accounts.rows.count) {
        ImGui::Spacing();
        ui_hint("No accounts yet. Add an API key, or a Claude Code / Codex / Antigravity sign-in.");
    }
}

static void draw_window() {
    const f32 fs = ImGui::GetFontSize();
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 list_w = floorf(fs * 17.0f);
    if (ui_begin_pane("##acct_list", ImVec2(list_w, 0.0f))) {
        const f32 btn_h = (ImGui::GetFrameHeight() + st.ItemSpacing.y) * 2.0f;
        if (ImGui::BeginChild("##acct_rows", ImVec2(0.0f, -btn_h))) draw_list();
        ImGui::EndChild();
        if (ImGui::Button("Add account…", ImVec2(-FLT_MIN, 0.0f))) select_account(0);
        const bool scanning = harness_ui_scanning();
        ImGui::BeginDisabled(scanning);
        if (ImGui::Button(scanning ? "Scanning…###scan" : "Scan for agents###scan", ImVec2(-FLT_MIN, 0.0f))) harness_ui_scan();
        ImGui::EndDisabled();
        ui_item_tooltip("Adds Claude Code, Codex and Antigravity accounts that use your normal login, for each one installed "
                              "that has none (also ones you removed).");
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##acct_detail", ImVec2(0.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding)) {
        if (s_status[0]) ui_colored_wrapped(ui_col_warn(), s_status);
        if (harness_ui_scan_message()[0]) ui_colored_wrapped(ui_col_dim(), harness_ui_scan_message());
        Account* a = s_sel ? acct_find(&g_accounts, s_sel) : nullptr;
        if (s_sel && !a) select_account(0);
        if (a) {
            acct_detail_draw(a);
        } else if (const u32 id = acct_add_form_draw(&s_add)) {
            select_account(id);
        }
    }
    ImGui::EndChild();
    draw_remove_popup();
}

APP_HOOK(accounts_ui_frame, HOOK_FRAME) {
    if (!s_open) return;
    ui_next_window_size(62.0f, 42.0f);
    if (s_focus_next) {
        ImGui::SetNextWindowFocus();
        s_focus_next = false;
    }
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking;
    if (ui_begin_dialog("Accounts###accounts_ui", &s_open, flags)) {
        const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        if (focused && !ImGui::GetIO().WantTextInput && !s_popup_was_open && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) s_open = false;
        draw_window();
        s_popup_was_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    } else {
        s_popup_was_open = false;
    }
    ImGui::End();
    if (!s_open) {
        acct_add_form_free(&s_add);
        acct_detail_reset();
    }
}
