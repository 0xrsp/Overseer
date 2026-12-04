// Accounts manager: Sign in with ChatGPT pieces (sign-in progress, sign-out, the detail-pane section, the one-time
// "You're using your ChatGPT plan" confirmation). Follows OpenAI's SIWC UI guidelines: "Continue with ChatGPT",
// "Using ChatGPT plan", "Manage usage" (chatgpt.com/settings/usage).
#include "acct/chatgpt.h"
#include "app/accounts_ui.h"
#include "app/app.h"
#include "app/model_catalog.h"
#include "app/panel.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "imgui.h"
#include <windows.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Used by accounts_ui_add.cpp / accounts_ui_detail.cpp.
void cgui_reset();
bool cgui_signin_row(u32 account, const char* button, bool force_consent, bool enabled);
bool cgui_finish(u32 account_id, char* err, u32 cap);
void cgui_detail(Account* a, f32 label_w);
void cgui_usage_line();
const char* cgui_demo();
bool cgui_usable(u32 account_id);

namespace {
struct SignOutJob {
    std::atomic<bool> done;
    std::atomic<i32> refs;
    u32 account;
    bool confirmed;
    char msg[512];
};
}  // namespace

static ChatGptSignIn* s_job;
static u32 s_job_account;               // 0 = the Add form
static char s_job_msg[512];             // last failure, shown under the button
static u32 s_msg_account = ~0u;
static SignOutJob* s_out;
static bool s_welcome;                  // show the first-sign-in confirmation
static i8 s_status_ok = -1;             // cached status of s_status_id (-1 = reload)
static u32 s_status_id;
static ChatGptStatus s_status;

static void wake() { app_wake(); }

const char* cgui_demo() {
    static char v[32];
    static bool read;
    if (!read) {
        read = true;
        wchar_t w[32];
        if (GetEnvironmentVariableW(L"ADE_DEMO_CHATGPT", w, 32)) utf8_from_wide(v, sizeof(v), w);
    }
    return v;
}

static void out_unref(SignOutJob* j) {
    if (j && j->refs.fetch_sub(1) == 1) free(j);
}

static DWORD WINAPI sign_out_thread(void* p) {
    SignOutJob* j = (SignOutJob*)p;
    j->confirmed = chatgpt_sign_out(j->account, j->msg, sizeof(j->msg));
    j->done.store(true);
    app_wake();
    out_unref(j);
    return 0;
}

void cgui_reset() {
    chatgpt_signin_release(s_job);
    s_job = nullptr;
    s_job_account = 0;
    s_job_msg[0] = 0;
    s_msg_account = ~0u;
    s_status_ok = -1;
}

static const ChatGptStatus* status(u32 id) {
    if (s_status_ok < 0 || s_status_id != id) {
        s_status_id = id;
        s_status_ok = chatgpt_status(id, &s_status) ? 1 : 0;
        if (!s_status_ok) s_status = {};
    }
    return &s_status;
}

bool cgui_usable(u32 account_id) {
    if (!strcmp(cgui_demo(), "signed-in") || !strcmp(cgui_demo(), "welcome")) return true;
    const ChatGptStatus* st = status(account_id);
    return st->signed_in && st->plan;
}

bool cgui_signin_row(u32 account, const char* button, bool force_consent, bool enabled) {
    const bool mine = s_job && s_job_account == account;
    const bool demo_wait = !account && !strcmp(cgui_demo(), "waiting");
    if (!mine && !demo_wait) {
        ImGui::BeginDisabled(!enabled || s_job != nullptr || (s_out && !s_out->done.load()));
        ImGui::PushStyleColor(ImGuiCol_Button, g_pal.primary);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        const bool go = ImGui::Button(button);
        ImGui::PopStyleColor(2);
        ImGui::EndDisabled();
        if (go) {
            s_job_msg[0] = 0;
            s_job = chatgpt_signin_start(account, force_consent, wake, s_job_msg, sizeof(s_job_msg));
            s_job_account = account;
            s_msg_account = account;
        }
        if (s_job_msg[0] && s_msg_account == account) ui_colored_wrapped(ui_col_error(), s_job_msg);
        return false;
    }
    const u8 st = demo_wait ? (u8)SIGNIN_WAITING : chatgpt_signin_state(s_job);
    if (st == SIGNIN_WAITING || st == SIGNIN_EXCHANGING) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(st == SIGNIN_WAITING ? "Waiting for the browser\xE2\x80\xA6" : "Finishing the sign-in\xE2\x80\xA6");
        ImGui::SameLine();
        if (ImGui::Button("Cancel") && s_job) chatgpt_signin_cancel(s_job);
        if (st == SIGNIN_WAITING) ui_hint("Sign in and review the permissions in your web browser, then come back here.");
        return false;
    }
    if (st == SIGNIN_OK) return true;           // the caller saves it with cgui_finish
    str_copy(s_job_msg, sizeof(s_job_msg), st == SIGNIN_CANCELLED ? "" : chatgpt_signin_message(s_job));
    chatgpt_signin_release(s_job);
    s_job = nullptr;
    return false;
}

bool cgui_finish(u32 account_id, char* err, u32 cap) {
    if (!s_job) return false;
    bool plan = false;
    char email[256];
    chatgpt_signin_identity(s_job, email, sizeof(email), &plan);
    const bool ok = chatgpt_signin_save(s_job, account_id, err, cap);
    chatgpt_signin_release(s_job);
    s_job = nullptr;
    s_status_ok = -1;
    if (ok && plan && !chatgpt_welcome_shown()) s_welcome = true;
    if (ok) catalog_refresh(account_id);
    return ok;
}

void cgui_usage_line() {
    ui_hint("Requests from this account use your ChatGPT plan's usage (Go, Plus, Pro, Business) instead of API billing.");
    ImGui::TextLinkOpenURL("Manage usage", CHATGPT_USAGE_URL);
}

static void welcome_popup() {
    if (s_welcome && !ImGui::IsPopupOpen("You're using your ChatGPT plan")) ImGui::OpenPopup("You're using your ChatGPT plan");
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 28.0f, 0.0f));
    if (!ImGui::BeginPopupModal("You're using your ChatGPT plan", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize))
        return;
    ImGui::TextWrapped("Eligible AI requests from this account in multi-acc-ade now use your ChatGPT plan. You can review usage "
                       "and set a limit for this app in ChatGPT settings.");
    ImGui::Spacing();
    ImGui::TextLinkOpenURL("Manage usage", CHATGPT_USAGE_URL);
    ImGui::Spacing();
    if (ImGui::Button("Got it") || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
        s_welcome = false;
        if (strcmp(cgui_demo(), "welcome") != 0) chatgpt_set_welcome_shown();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

static void expiry_text(u64 expires_at, char* out, u32 cap) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const u64 now = ((((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000000ull) - 11644473600ull;
    if (!expires_at) str_copy(out, cap, "renewed automatically");
    else if (expires_at <= now) str_copy(out, cap, "expired; renewed on the next request");
    else snprintf(out, cap, "valid for %llu more min, renewed automatically", (unsigned long long)((expires_at - now) / 60));
}

void cgui_detail(Account* a, f32 label_w) {
    ChatGptStatus st = *status(a->id);
    static bool demo_welcome = !strcmp(cgui_demo(), "welcome");
    if (demo_welcome) {
        demo_welcome = false;
        s_welcome = true;
    }
    if (!strcmp(cgui_demo(), "signed-in") || !strcmp(cgui_demo(), "welcome")) {
        st = {};
        st.registered = st.signed_in = st.plan = true;
        str_copy(st.email, sizeof(st.email), "you@example.com");
        str_copy(st.name, sizeof(st.name), "Your Name");
        GetSystemTimeAsFileTime((FILETIME*)&st.expires_at);
        st.expires_at = st.expires_at / 10000000ull - 11644473600ull + 47 * 60;
    }
    if (s_out && s_out->done.load()) {
        str_copy(s_job_msg, sizeof(s_job_msg), s_out->msg);
        s_msg_account = s_out->account;
        out_unref(s_out);
        s_out = nullptr;
        s_status_ok = -1;
        catalog_refresh(a->id);
        st = *status(a->id);
    }

    ImGui::SeparatorText("ChatGPT sign-in");
    ui_row_label("Status", label_w);
    char line[600];
    if (st.signed_in) {
        snprintf(line, sizeof(line), "Signed in as %s%s%s%s", st.email[0] ? st.email : "(no email)", st.name[0] ? " (" : "", st.name,
                 st.name[0] ? ")" : "");
        ImGui::TextColored(st.plan ? ui_col_ok() : ui_col_warn(), "%s", line);
        if (!st.plan) {
            ui_row_indent(label_w);
            ui_colored_wrapped(ui_col_warn(), "ChatGPT plan usage wasn't allowed at sign-in, so this account can't run requests. "
                                              "Enable it below, or use an OpenAI API key account instead.");
        } else {
            ui_row_label("Access", label_w);
            expiry_text(st.expires_at, line, sizeof(line));
            ImGui::TextDisabled("%s", line);
        }
    } else {
        ImGui::TextColored(ui_col_warn(), "%s", st.registered ? "Signed out" : "Not signed in");
    }

    ui_row_indent(label_w);
    ImGui::BeginGroup();
    const bool busy = s_out && !s_out->done.load();
    const char* btn = !st.signed_in ? "Continue with ChatGPT" : st.plan ? "Sign in again" : "Enable ChatGPT plan usage";
    if (cgui_signin_row(a->id, btn, st.signed_in && !st.plan, !busy)) {
        char err[256] = "";
        if (!cgui_finish(a->id, err, sizeof(err))) {
            str_copy(s_job_msg, sizeof(s_job_msg), err);
            s_msg_account = a->id;
        }
        acct_ui_changed();
    }
    if (st.signed_in && !(s_job && s_job_account == a->id)) {
        ImGui::SameLine();
        ImGui::BeginDisabled(busy || s_job != nullptr);
        if (ImGui::Button(busy ? "Signing out\xE2\x80\xA6" : "Sign out")) {
            SignOutJob* j = (SignOutJob*)calloc(1, sizeof(SignOutJob));
            if (j) {
                j->account = a->id;
                j->refs.store(2);
                HANDLE t = CreateThread(nullptr, 0, sign_out_thread, j, 0, nullptr);
                if (t) {
                    CloseHandle(t);
                    s_out = j;
                } else {
                    free(j);
                }
            }
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Ends this app's session at OpenAI and deletes the tokens from Windows Credential Manager.");
    }
    if (s_job_msg[0] && s_msg_account == a->id && !(s_job && s_job_account == a->id)) ui_colored_wrapped(ui_col_warn(), s_job_msg);
    ImGui::EndGroup();

    ui_row_indent(label_w);
    ImGui::BeginGroup();
    cgui_usage_line();
    ImGui::EndGroup();
    welcome_popup();
}

APP_HOOK(cgui_shutdown, HOOK_SHUTDOWN) {
    chatgpt_signin_release(s_job);
    s_job = nullptr;
    out_unref(s_out);
    s_out = nullptr;
}
