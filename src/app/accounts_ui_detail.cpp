// Accounts manager: detail pane of an existing account (label, color, key, base URL, Test, defaults, options,
// usage, remove). Harness specifics are in accounts_ui_harness.cpp.
#include "acct/plan_usage.h"
#include "acct/usage.h"
#include "agent/ratelimit.h"
#include "app/accounts_ui.h"
#include "app/app.h"
#include "app/model_catalog.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "text/usage_fmt.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "imgui.h"
#include "llm/provider.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// accounts_ui_chatgpt.cpp
void cgui_reset();
void cgui_detail(Account* a, f32 label_w);
bool cgui_usable(u32 account_id);

static i8 s_key_state = -1;             // -1 unknown, 0 no key stored, 1 stored
static bool s_replacing;
static char s_key[1024];
static char s_key_msg[160];
static bool s_tested;                   // the Test button was used for this selection

void acct_detail_reset() {
    cgui_reset();
    s_key_state = -1;
    s_replacing = false;
    s_tested = false;
    s_key_msg[0] = 0;
    SecureZeroMemory(s_key, sizeof(s_key));
}

static bool key_stored(u32 id) {
    char* buf = (char*)malloc(ACCT_SECRET_MAX);
    if (!buf) return false;
    u32 len = 0;
    const bool ok = acct_secret_get(id, buf, ACCT_SECRET_MAX, &len) && len > 0;
    SecureZeroMemory(buf, ACCT_SECRET_MAX);
    free(buf);
    return ok;
}

static void save_key(Account* a) {
    const char* p = s_key;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    u32 n = (u32)strlen(p);
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\t' || p[n - 1] == '\r' || p[n - 1] == '\n')) --n;
    if (n && acct_secret_set(a->id, p, n)) {
        s_key_state = 1;
        s_replacing = false;
        str_copy(s_key_msg, sizeof(s_key_msg), "Key saved.");
        catalog_refresh(a->id);
        s_tested = true;
    } else {
        str_copy(s_key_msg, sizeof(s_key_msg), n ? "Couldn't store the key in Windows Credential Manager." : "The key is empty.");
    }
    SecureZeroMemory(s_key, sizeof(s_key));
}

static void draw_key_row(Account* a, f32 label_w, f32 field_w) {
    if (s_key_state < 0) s_key_state = key_stored(a->id) ? 1 : 0;
    ui_row_label("API key", label_w);
    if (s_key_state == 1 && !s_replacing) {
        ImGui::TextUnformatted("•••• set");
        ImGui::SameLine();
        if (ImGui::Button("Replace…")) {
            s_replacing = true;
            s_key_msg[0] = 0;
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove key")) {
            acct_secret_delete(a->id);
            s_key_state = 0;
            str_copy(s_key_msg, sizeof(s_key_msg), "Key removed from Windows Credential Manager.");
        }
    } else {
        const f32 btn = ImGui::CalcTextSize("Cancel").x + ImGui::CalcTextSize("Save").x + ImGui::GetStyle().FramePadding.x * 4.0f +
                        ImGui::GetStyle().ItemSpacing.x * 2.0f;
        ui_secret_input("##key", a->provider == PROV_COMPAT ? "optional for local servers" : "paste the key", s_key, sizeof(s_key),
                        field_w - btn);
        ImGui::SameLine();
        ImGui::BeginDisabled(!s_key[0]);
        if (ImGui::Button("Save")) save_key(a);
        ImGui::EndDisabled();
        if (s_replacing) {
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) {
                s_replacing = false;
                SecureZeroMemory(s_key, sizeof(s_key));
            }
        }
    }
    if (s_key_msg[0]) {
        ui_row_indent(label_w);
        ImGui::TextDisabled("%s", s_key_msg);
    } else if (s_key_state == 0 && a->provider != PROV_COMPAT) {
        ui_row_indent(label_w);
        ui_colored_wrapped(ui_col_warn(), "No key stored: this account can't be used until you add one.");
    }
}

static void draw_test_row(Account* a, f32 label_w, bool usable) {
    ui_row_indent(label_w);
    char err[256];
    const bool no_key = !usable;
    const u8 st = no_key ? (u8)CAT_NEVER : catalog_state(a->id, err, sizeof(err));
    ImGui::BeginDisabled(st == CAT_RUNNING || no_key);
    if (ImGui::Button("Test")) {
        catalog_refresh(a->id);
        s_tested = true;
    }
    ImGui::EndDisabled();
    ui_item_tooltip(a->kind == ACCT_CHATGPT ? "Lists the models your ChatGPT plan offers (no usage is spent) and refreshes the model list."
                                                  : "Lists the models with this account's key (no tokens are spent) and refreshes the model list.");
    if (st == CAT_NEVER) return;
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (st == CAT_RUNNING) {
        ImGui::TextDisabled("Testing…");
    } else if (st == CAT_OK) {
        const u32 n = catalog_listed_count(a->id);
        ImGui::TextColored(s_tested ? ui_col_ok() : ui_col_dim(), "OK: %u model%s available.", n, n == 1 ? "" : "s");
    } else if (st == CAT_FAILED) {
        ImGui::TextColored(ui_col_error(), "Failed");
        ui_row_indent(label_w);
        ui_colored_wrapped(ui_col_error(), err);
    }
}

static void draw_header(Account* a) {
    const f32 fs = ImGui::GetFontSize();
    const f32 right_edge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    if (ui_color_chip_edit("color", &a->color)) acct_ui_changed();
    ImGui::SameLine();
    const bool is_default = g_config.default_account == a->id;
    const f32 right_w = is_default ? ImGui::CalcTextSize("Default account").x : ImGui::CalcTextSize("Set as default").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetNextItemWidth(fminf(fs * 20.0f, ImGui::GetContentRegionAvail().x - right_w - fs));
    if (ImGui::InputTextWithHint("##label", "Label", a->label, sizeof(a->label))) acct_ui_changed();
    ImGui::SameLine(right_edge - right_w);
    if (is_default) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(g_pal.primary, "Default account");
    } else if (ImGui::Button("Set as default")) {
        g_config.default_account = a->id;
        state_config_changed();
    }
    char added[48], line[160];
    ui_time_ago(a->created_ms, added, sizeof(added));
    snprintf(line, sizeof(line), "%s · %s · added %s", a->kind == ACCT_HARNESS ? "Harness agent" : ui_provider_name(a->provider),
             ui_account_kind_name(a->kind, a->harness), added);
    ImGui::TextDisabled("%s", line);
}

// yyyymmdd of today minus `days` (local).
static u32 day_minus(u32 days) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER v;
    v.LowPart = ft.dwLowDateTime;
    v.HighPart = ft.dwHighDateTime;
    v.QuadPart -= (u64)days * 24 * 3600 * 10000000ull;
    ft.dwLowDateTime = v.LowPart;
    ft.dwHighDateTime = v.HighPart;
    FileTimeToSystemTime(&ft, &st);
    return (u32)st.wYear * 10000 + (u32)st.wMonth * 100 + st.wDay;
}

static void usage_rows(const Account* a, f32 label_w) {
    const u32 today = usage_today();
    auto line = [&](const char* label, const UsageRow& u) {
        ui_row_label(label, label_w);
        char tok[32], cost[32];
        ui_fmt_tokens(u.input + u.output + u.cache_read + u.cache_write, tok, sizeof(tok));
        ui_fmt_cost(u.cost_micro_usd, cost, sizeof(cost));
        ImGui::Text("%u request%s · %s tokens · %s", u.requests, u.requests == 1 ? "" : "s", tok, cost);
    };
    line("Today", usage_sum(a->id, today, today));
    line("Last 7 days", usage_sum(a->id, day_minus(6), today));
    line("Last 30 days", usage_sum(a->id, day_minus(29), today));
    line("All time", usage_sum(a->id, 0, 0));
}

// Rate-limit headers of the last response (API keys, ChatGPT plans).
static void rate_rows(const Account* a, f32 label_w) {
    RateLimits r;
    if (!ratelimit_get(a->id, &r) || !r.time_ms) return;
    const u64 now = tr_now_ms();
    char text[320], ago[48];
    ratelimit_describe(&r, now, text, sizeof(text));
    if (!text[0]) return;
    ui_row_label("Rate limits", label_w);
    ImGui::TextWrapped("%s", text);
    sui_relative_time(now, r.time_ms, ago, sizeof(ago));
    ui_row_indent(label_w);
    ImGui::TextDisabled("from the last response, %s", ago);
}

// Plan usage of a harness account: windows with bars, last turn's context, refresh state.
static void plan_rows(const Account* a, f32 label_w) {
    const u64 now = tr_now_ms();
    PlanUsage p;
    const bool known = plan_usage_get(a->id, &p);
    sessui_usage_refresh(a, 10 * 60 * 1000, false);     // opening the account refreshes stale numbers
    if (a->harness == HARNESS_CLAUDE) {
        ui_row_indent(label_w);
        ImGui::BeginDisabled(p.refreshing);
        if (ImGui::Button(p.refreshing ? "Refreshing…###plan_refresh" : "Refresh###plan_refresh")) sessui_usage_refresh(a, 0, true);
        ImGui::EndDisabled();
        ui_item_tooltip("Asks Claude Code for the plan's limits (its /usage command: no model turn, no tokens spent).");
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        if (p.windows_ms) {
            char ago[48];
            sui_relative_time(now, p.windows_ms, ago, sizeof(ago));
            ImGui::TextDisabled("Updated %s", ago);
        } else if (!p.refreshing) {
            ImGui::TextDisabled("Not checked yet");
        }
        if (p.refreshing) app_wake_in(0.5);
    }
    if (p.note[0]) {
        ui_row_indent(label_w);
        ui_colored_wrapped(p.unavailable ? ui_col_dim() : ui_col_warn(), p.note);
    }
    if (!known) return;
    if (p.plan[0]) {
        ui_row_label("Plan", label_w);
        ImGui::Text("Claude %s", p.plan);
    }
    const f32 bar_w = ImGui::GetFontSize() * 10.0f;
    for (u32 i = 0; i < p.win_count; ++i) {
        const PlanWindow* w = &p.win[i];
        if (w->pct < 0) continue;
        ui_row_label(w->label, label_w);
        char pct[16];
        snprintf(pct, sizeof(pct), "%.0f%%", w->pct);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, w->pct >= 90 ? ui_col_error() : w->pct >= 70 ? ui_col_warn() : g_pal.primary);
        ImGui::ProgressBar(w->pct / 100.0f, ImVec2(bar_w, 0.0f), pct);
        ImGui::PopStyleColor();
        char when[48] = "";
        if (w->resets_ms) ufmt_reset(w->resets_ms, now, when, sizeof(when));
        else str_copy(when, sizeof(when), w->resets_text);
        if (when[0]) {
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("resets %s", when);
        }
    }
    if (p.extra[0]) {
        ui_row_indent(label_w);
        ImGui::TextDisabled("%s", p.extra);
    }
    if (p.status == PLS_REJECTED || p.status == PLS_WARNING) {
        ui_row_indent(label_w);
        ui_colored_wrapped(p.status == PLS_REJECTED ? ui_col_error() : ui_col_warn(),
                           p.status == PLS_REJECTED ? "The last turn hit a plan limit." : "The last turn was close to a plan limit.");
    }
    if (p.ctx_size) {
        ui_row_label("Last session", label_w);
        char used[16], size[16], cost[32];
        ui_fmt_tokens(p.ctx_used, used, sizeof(used));
        ui_fmt_tokens(p.ctx_size, size, sizeof(size));
        ufmt_cost(p.session_cost_usd > 0 ? (u64)(p.session_cost_usd * 1e6 + 0.5) : 0, cost, sizeof(cost));
        ImGui::Text("context %s of %s (%.0f%%)%s%s", used, size, p.ctx_used * 100.0 / p.ctx_size, cost[0] ? " · cost " : "", cost);
    }
}

static void draw_usage(const Account* a, f32 label_w) {
    if (a->kind == ACCT_HARNESS) plan_rows(a, label_w);
    else rate_rows(a, label_w);
    usage_rows(a, label_w);
    char used[48];
    ui_time_ago(a->last_used_ms, used, sizeof(used));
    ui_row_label("Last used", label_w);
    ImGui::TextUnformatted(used);
}

void acct_detail_draw(Account* a) {
    const f32 label_w = acct_ui_label_w();
    const f32 field_w = ui_field_w(label_w, 22.0f);
    ImGui::PushID((int)a->id);
    draw_header(a);

    if (a->kind == ACCT_API_KEY) {
        ImGui::SeparatorText("Connection");
        draw_key_row(a, label_w, field_w);
        const ProviderAdapter* ad = provider_adapter(a->provider);
        ui_row_label("Base URL", label_w);
        ImGui::SetNextItemWidth(field_w);
        if (ImGui::InputTextWithHint("##base", ad && ad->default_base_url ? ad->default_base_url : "", a->base_url, sizeof(a->base_url)))
            acct_ui_changed();
        if (ImGui::IsItemDeactivatedAfterEdit()) catalog_refresh(a->id);
        ui_help_marker(a->provider == PROV_COMPAT ? "The server's address without /v1." : "Empty = the provider's default. Only change it for a proxy or gateway.");
        if (s_key_state != 0) acct_ui_base_url_warning(a->base_url, label_w);
        draw_test_row(a, label_w, s_key_state != 0 || a->provider == PROV_COMPAT);
    } else if (a->kind == ACCT_HARNESS) {
        acct_harness_draw(a, label_w);
    } else if (a->kind == ACCT_CHATGPT) {
        cgui_detail(a, label_w);
        draw_test_row(a, label_w, cgui_usable(a->id));
    }

    if (a->kind != ACCT_HARNESS) {
        ImGui::SeparatorText("Defaults for new sessions");
        // Without a choice of its own the account follows Settings → Models (shown by name, never "Default").
        const u8 slot = state_model_slot(a);
        const ModelDefault* md = slot < MSLOT_COUNT ? &g_config.model_defaults[slot] : nullptr;
        char inh_model[96] = "";
        CatalogEntry first[1];
        if (md && md->model[0]) str_copy(inh_model, sizeof(inh_model), md->model);
        else if (catalog_models(a->id, first, 1) && first[0].caps && first[0].caps->id) str_copy(inh_model, sizeof(inh_model), first[0].caps->id);
        ui_row_label("Model", label_w);
        if (ui_model_combo("##model", a->id, a->model, sizeof(a->model), md ? "Follow Settings \xE2\x86\x92 Models" : "First listed", inh_model, field_w))
            acct_ui_changed();
        ui_row_label("Effort", label_w);
        if (ui_effort_combo("##effort", a->id, a->model[0] ? a->model : inh_model, &a->effort, "Follow Settings \xE2\x86\x92 Models",
                            md ? md->effort : (u8)EFF_HIGH, field_w))
            acct_ui_changed();
        ui_row_indent(label_w);
        ui_hint("A project's defaults win over these; these win over Settings \xE2\x86\x92 Models.");
    }

    ImGui::SeparatorText("Options");
    bool shown = !(a->flags & AF_DISABLED);
    if (ui_checkbox("Show in the chat's account list", &shown)) {
        a->flags = (u8)(shown ? a->flags & ~AF_DISABLED : a->flags | AF_DISABLED);
        acct_ui_changed();
    }
    if (a->kind == ACCT_API_KEY) {
        bool rotate = a->flags & AF_ROTATE;
        if (ui_checkbox("Use in rotation on rate limits", &rotate)) {
            a->flags = (u8)(rotate ? a->flags | AF_ROTATE : a->flags & ~AF_ROTATE);
            acct_ui_changed();
        }
        ui_help_marker("When another key of this provider hits its rate limit, the session may switch to this one. Rotation only ever switches between your own API keys, never between subscription sign-ins.");
    }

    ImGui::SeparatorText("Usage");
    draw_usage(a, label_w);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    if (ui_danger_button("Remove account…")) accounts_ui_ask_remove(a->id);
    ImGui::PopID();
}
