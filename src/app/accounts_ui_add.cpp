// Accounts manager: the "Add account" form (provider + kind, label, color, key, base URL, Test; for OpenAI also
// Sign in with ChatGPT, which creates the account once the browser sign-in succeeded).
#include "acct/accounts.h"
#include "acct/chatgpt.h"
#include "app/accounts_ui.h"
#include "app/model_catalog.h"
#include "app/model_catalog_fetch.h"
#include "app/model_catalog_merge.h"
#include "app/state.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "imgui.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {
struct AddChoice {
    u8 provider;
    const char* name;
    const char* desc;
};
const AddChoice ADD_CHOICES[] = {
    { PROV_ANTHROPIC, "Anthropic", "Claude API key from the Claude Console" },
    { PROV_OPENAI, "OpenAI", "API key from the OpenAI platform" },
    { PROV_GOOGLE, "Google", "Gemini API key from Google AI Studio" },
    { PROV_COMPAT, "OpenAI-compatible", "Ollama, LM Studio, OpenRouter, vLLM, …" },
    { PROV_HARNESS, "Harness agent", "Claude Code, Codex or Antigravity, signed in with your plan" },
};
constexpr u8 CHOICE_OPENAI = 1;
constexpr u8 CHOICE_HARNESS = 4;
}  // namespace

// accounts_ui_chatgpt.cpp
void cgui_reset();
bool cgui_signin_row(u32 account, const char* button, bool force_consent, bool enabled);
bool cgui_finish(u32 account_id, char* err, u32 cap);
void cgui_usage_line();
const char* cgui_demo();

static bool agy_exists() {
    for (u32 i = 0; i < g_accounts.rows.count; ++i)
        if (g_accounts.rows.data[i].kind == ACCT_HARNESS && g_accounts.rows.data[i].harness == HARNESS_AGY) return true;
    return false;
}

static const char* adapter_default_url(u8 provider) {
    const ProviderAdapter* a = provider_adapter(provider);
    return a && a->default_base_url ? a->default_base_url : "";
}

static void auto_label(AcctAddForm* f) {
    if (f->label_edited) return;
    const AddChoice* c = &ADD_CHOICES[f->choice];
    char base[64];
    if (f->kind == ACCT_HARNESS) str_copy(base, sizeof(base), ui_account_kind_name(ACCT_HARNESS, f->harness));
    else if (f->kind == ACCT_CHATGPT) str_copy(base, sizeof(base), "ChatGPT plan");
    else if (c->provider == PROV_COMPAT) str_copy(base, sizeof(base), "Local models");
    else snprintf(base, sizeof(base), "%s key", c->name);
    // "Anthropic key", "Anthropic key 2", ... (first free).
    for (u32 n = 1; n < 100; ++n) {
        if (n == 1) str_copy(f->label, sizeof(f->label), base);
        else snprintf(f->label, sizeof(f->label), "%s %u", base, n);
        bool taken = false;
        for (u32 i = 0; i < g_accounts.rows.count && !taken; ++i) taken = str_ieq(g_accounts.rows.data[i].label, f->label);
        if (!taken) break;
    }
}

static void stop_test(AcctAddForm* f) {
    model_fetch_release(f->test);
    f->test = nullptr;
    f->test_state = 0;
    f->test_msg[0] = 0;
}

void acct_add_form_reset(AcctAddForm* f, u8 choice) {
    stop_test(f);
    cgui_reset();
    SecureZeroMemory(f->key, sizeof(f->key));
    const u32 color = ui_chip_preset(g_accounts.rows.count);
    memset(f, 0, sizeof(*f));
    f->choice = choice < ARRAY_COUNT(ADD_CHOICES) ? choice : 0;
    f->kind = f->choice == CHOICE_HARNESS ? ACCT_HARNESS : ACCT_API_KEY;
    f->harness = HARNESS_CLAUDE;
    f->color = color;
    str_copy(f->base_url, sizeof(f->base_url), adapter_default_url(ADD_CHOICES[f->choice].provider));
    if (f->choice == CHOICE_OPENAI && cgui_demo()[0]) f->kind = ACCT_CHATGPT;     // ADE_DEMO_CHATGPT (GUI checks)
    auto_label(f);
}

void acct_add_form_free(AcctAddForm* f) {
    stop_test(f);
    cgui_reset();
    SecureZeroMemory(f->key, sizeof(f->key));
}

// Key as pasted, without surrounding whitespace / line breaks.
static void trimmed_key(const char* in, char* out, u32 cap) {
    while (*in == ' ' || *in == '\t' || *in == '\r' || *in == '\n') ++in;
    u32 n = (u32)strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '\t' || in[n - 1] == '\r' || in[n - 1] == '\n')) --n;
    if (n >= cap) n = cap - 1;
    memcpy(out, in, n);
    out[n] = 0;
}

static void poll_test(AcctAddForm* f) {
    if (!f->test) return;
    const u8 st = model_fetch_state(f->test);
    if (st == FETCH_RUNNING) return;
    if (st == FETCH_OK) {
        const Vec<ModelInfo>* m = model_fetch_models(f->test);
        u32 n = 0;
        for (u32 i = 0; i < m->count; ++i) n += catalog_id_wanted(ADD_CHOICES[f->choice].provider, m->data[i].id);
        snprintf(f->test_msg, sizeof(f->test_msg), "OK: %u model%s available.", n, n == 1 ? "" : "s");
        f->test_state = 2;
    } else {
        str_copy(f->test_msg, sizeof(f->test_msg), model_fetch_error(f->test));
        f->test_state = 3;
    }
    model_fetch_release(f->test);
    f->test = nullptr;
}

static void start_test(AcctAddForm* f) {
    stop_test(f);
    char key[sizeof(f->key)];
    trimmed_key(f->key, key, sizeof(key));
    f->test = model_fetch_start(ADD_CHOICES[f->choice].provider, f->base_url, key, f->test_msg, sizeof(f->test_msg));
    SecureZeroMemory(key, sizeof(key));
    f->test_state = f->test ? 1 : 3;
}

static u32 add_account(AcctAddForm* f, char* err, u32 cap) {
    const u8 provider = ADD_CHOICES[f->choice].provider;
    Account proto = {};
    proto.provider = provider;
    proto.kind = f->kind;
    proto.harness = f->kind == ACCT_HARNESS ? f->harness : (u8)HARNESS_NONE;
    proto.effort = EFF_DEFAULT;
    proto.color = f->color;
    str_copy(proto.label, sizeof(proto.label), f->label[0] ? f->label : ui_account_kind_name(f->kind, f->harness));
    if (f->kind == ACCT_API_KEY && (provider == PROV_COMPAT || strcmp(f->base_url, adapter_default_url(provider))))
        str_copy(proto.base_url, sizeof(proto.base_url), f->base_url);
    const u32 id = acct_add(&g_accounts, &proto);
    if (!id) {
        str_copy(err, cap, f->kind == ACCT_HARNESS ? "Couldn't create the account's config folder." : "Couldn't add the account.");
        return 0;
    }
    if (f->kind == ACCT_API_KEY) {
        char key[sizeof(f->key)];
        trimmed_key(f->key, key, sizeof(key));
        if (key[0] && !acct_secret_set(id, key, (u32)strlen(key)))
            str_copy(err, cap, "Added, but the key couldn't be stored in Windows Credential Manager.");
        SecureZeroMemory(key, sizeof(key));
        SecureZeroMemory(f->key, sizeof(f->key));
        catalog_refresh(id);
    }
    if (!acct_find((const AcctTable*)&g_accounts, g_config.default_account)) {
        g_config.default_account = id;
        state_config_changed();
    }
    acct_ui_changed();
    return id;
}

static void draw_harness_choice(AcctAddForm* f, f32 label_w) {
    const bool agy_taken = agy_exists();
    if (f->harness == HARNESS_AGY && agy_taken) f->harness = HARNESS_CLAUDE;
    ui_row_label("Agent", label_w);
    const u8 hs[] = { HARNESS_CLAUDE, HARNESS_CODEX, HARNESS_AGY };
    for (u8 h : hs) {
        if (h != HARNESS_CLAUDE) ImGui::SameLine();
        ImGui::BeginDisabled(h == HARNESS_AGY && agy_taken);
        if (ImGui::RadioButton(ui_account_kind_name(ACCT_HARNESS, h), f->harness == h)) {
            f->harness = h;
            auto_label(f);
        }
        ImGui::EndDisabled();
        if (h == HARNESS_AGY && agy_taken) ui_item_tooltip("There already is an Antigravity account (one per Windows user).");
    }
    ui_row_indent(label_w);
    ImGui::BeginGroup();
    if (f->harness == HARNESS_CLAUDE)
        ui_hint("Runs your installed Claude Code, unmodified, with its own config folder for this account "
                "(CLAUDE_CONFIG_DIR). Sign in after adding it; the login stays in that folder and this app never reads it.");
    else if (f->harness == HARNESS_CODEX)
        ui_hint("Runs your installed Codex, unmodified, with its own config folder for this account (CODEX_HOME). Sign in "
                "after adding it; the login stays in that folder and this app never reads it.");
    else
        ui_hint("Antigravity keeps one login per Windows user (in Windows Credential Manager) and has no supported way to "
                "keep several, so there can be one Antigravity account. Its login is managed by Antigravity itself.");
    char exe[512];
    if (acct_harness_exe(f->harness, exe, sizeof(exe))) {
        char msg[600];
        snprintf(msg, sizeof(msg), "Found: %s", exe);
        ui_hint(msg);
    } else {
        ImGui::TextColored(ui_col_warn(), "Not installed (not found on PATH).");
        ImGui::SameLine();
        ImGui::TextLinkOpenURL("Install instructions", acct_harness_docs_url(f->harness));
    }
    ImGui::EndGroup();
}

// Sign in with ChatGPT: the account is created only after the browser sign-in was verified.
static u32 draw_chatgpt(AcctAddForm* f, f32 label_w) {
    ui_row_indent(label_w);
    ImGui::BeginGroup();
    ui_hint("Sign in with your ChatGPT account in your web browser and allow \"Use your ChatGPT plan\". The app gets tokens for "
            "OpenAI's Responses API only: no password, no access to your ChatGPT conversations. Tokens are kept in Windows "
            "Credential Manager.");
    cgui_usage_line();
    ImGui::EndGroup();
    ImGui::Spacing();
    ui_row_indent(label_w);
    ImGui::BeginGroup();
    u32 added = 0;
    if (cgui_signin_row(0, "Continue with ChatGPT", false, f->label[0] != 0)) {
        f->err[0] = 0;
        Account proto = {};
        proto.provider = PROV_OPENAI;
        proto.kind = ACCT_CHATGPT;
        proto.effort = EFF_DEFAULT;
        proto.color = f->color;
        str_copy(proto.label, sizeof(proto.label), f->label[0] ? f->label : "ChatGPT plan");
        added = acct_add(&g_accounts, &proto);
        if (!added) {
            str_copy(f->err, sizeof(f->err), "Couldn't add the account.");
            cgui_reset();
        } else {
            cgui_finish(added, f->err, sizeof(f->err));
            if (!acct_find((const AcctTable*)&g_accounts, g_config.default_account)) {
                g_config.default_account = added;
                state_config_changed();
            }
            acct_ui_changed();
            acct_add_form_reset(f, f->choice);
        }
    }
    if (f->err[0]) ui_colored_wrapped(ui_col_warn(), f->err);
    ImGui::EndGroup();
    return added;
}

u32 acct_add_form_draw(AcctAddForm* f) {
    const f32 fs = ImGui::GetFontSize();
    const f32 label_w = acct_ui_label_w();
    const f32 field_w = ui_field_w(label_w, 22.0f);
    poll_test(f);
    if (f->choice >= ARRAY_COUNT(ADD_CHOICES)) acct_add_form_reset(f, 0);

    ImGui::SeparatorText("Add an account");
    f32 desc_x = 0.0f;
    for (const AddChoice& c : ADD_CHOICES) desc_x = fmaxf(desc_x, ImGui::CalcTextSize(c.name).x);
    desc_x = floorf(ImGui::GetCursorPosX() + ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + desc_x + fs * 1.5f);
    for (u8 i = 0; i < ARRAY_COUNT(ADD_CHOICES); ++i) {
        ImGui::PushID(i);
        if (ImGui::RadioButton(ADD_CHOICES[i].name, f->choice == i) && f->choice != i) {
            const u32 color = f->color;
            const bool edited = f->label_edited;
            char label[64];
            str_copy(label, sizeof(label), f->label);
            acct_add_form_reset(f, i);
            f->color = color;
            if (edited) {
                f->label_edited = true;
                str_copy(f->label, sizeof(f->label), label);
            }
            f->err[0] = 0;
        }
        ImGui::SameLine(desc_x);
        ImGui::TextDisabled("%s", ADD_CHOICES[i].desc);
        ImGui::PopID();
    }
    const u8 provider = ADD_CHOICES[f->choice].provider;

    ImGui::SeparatorText("Details");
    if (provider == PROV_OPENAI) {
        ui_row_label("Sign-in", label_w);
        u8 kind = f->kind;
        if (ImGui::RadioButton("API key", kind == ACCT_API_KEY)) kind = ACCT_API_KEY;
        ImGui::SameLine();
        if (ImGui::RadioButton("ChatGPT plan (Sign in with ChatGPT)", kind == ACCT_CHATGPT)) kind = ACCT_CHATGPT;
        if (kind != f->kind) {
            cgui_reset();
            stop_test(f);
            f->kind = kind;
            f->err[0] = 0;
            auto_label(f);
        }
    }
    if (f->kind == ACCT_HARNESS) draw_harness_choice(f, label_w);

    ui_row_label("Label", label_w);
    ImGui::SetNextItemWidth(field_w - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
    if (ImGui::InputText("##label", f->label, sizeof(f->label))) f->label_edited = true;
    ImGui::SameLine();
    ui_color_chip_edit("color", &f->color);

    if (f->kind == ACCT_API_KEY) {
        ui_row_label("API key", label_w);
        const char* hint = provider == PROV_ANTHROPIC ? "sk-ant-…" : provider == PROV_OPENAI ? "sk-…" : provider == PROV_GOOGLE ? "AIza…"
                                                                                                                       : "optional for local servers";
        ui_secret_input("##key", hint, f->key, sizeof(f->key), field_w);
        ui_row_indent(label_w);
        ui_hint("Stored in Windows Credential Manager, never in a settings file.");
        const char* def = adapter_default_url(provider);
        if (provider == PROV_COMPAT) {
            ui_row_label("Base URL", label_w);
            ImGui::SetNextItemWidth(field_w);
            ImGui::InputTextWithHint("##base", def, f->base_url, sizeof(f->base_url));
            ui_row_indent(label_w);
            ui_hint("The server's address without /v1, e.g. http://localhost:11434 (Ollama), http://localhost:1234 (LM Studio), "
                    "https://openrouter.ai/api.");
            if (f->key[0]) acct_ui_base_url_warning(f->base_url, label_w);
        } else {
            ImGui::SetCursorPosX(label_w);
            if (ImGui::TreeNode("Advanced")) {
                ui_row_label("Base URL", label_w);
                ImGui::SetNextItemWidth(field_w);
                ImGui::InputTextWithHint("##base", def, f->base_url, sizeof(f->base_url));
                ui_row_indent(label_w);
                ui_hint("Only change it for a proxy or gateway.");
                ImGui::TreePop();
            }
            acct_ui_base_url_warning(f->base_url, label_w);
        }
    }

    if (f->kind == ACCT_CHATGPT) return draw_chatgpt(f, label_w);

    ImGui::Spacing();
    ui_row_indent(label_w);
    u32 added = 0;
    const bool key_needed = f->kind == ACCT_API_KEY && provider != PROV_COMPAT;
    const bool key_ok = !key_needed || f->key[0];
    if (f->kind == ACCT_API_KEY) {
        ImGui::BeginDisabled(!key_ok || f->test_state == 1);
        if (ImGui::Button("Test")) start_test(f);
        ImGui::EndDisabled();
        ui_item_tooltip("Lists the models with this key (no tokens are spent).");
        ImGui::SameLine();
    }
    ImGui::BeginDisabled(!key_ok || !f->label[0]);
    if (ImGui::Button("Add account")) {
        f->err[0] = 0;
        added = add_account(f, f->err, sizeof(f->err));
        if (added) acct_add_form_reset(f, f->choice);
    }
    ImGui::EndDisabled();
    if (f->test_state) {
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        if (f->test_state == 1) ImGui::TextDisabled("Testing…");
        else ImGui::TextColored(f->test_state == 2 ? ui_col_ok() : ui_col_error(), "%s", f->test_state == 2 ? f->test_msg : "Failed");
        if (f->test_state == 3) {
            ui_row_indent(label_w);
            ui_colored_wrapped(ui_col_error(), f->test_msg);
        }
    }
    if (f->err[0]) {
        ui_row_indent(label_w);
        ui_colored_wrapped(ui_col_warn(), f->err);
    }
    return added;
}
