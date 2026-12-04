// Account / model / effort / permission-mode combos (app/ui_widgets.h).
#include "app/model_catalog.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

const char* ui_provider_name(u8 provider) {
    switch (provider) {
        case PROV_ANTHROPIC: return "Anthropic";
        case PROV_OPENAI: return "OpenAI";
        case PROV_GOOGLE: return "Google";
        case PROV_COMPAT: return "OpenAI-compatible";
        case PROV_HARNESS: return "Harness agents";
        default: return "Other";
    }
}

const char* ui_effort_name(u8 effort) {
    static const char* const NAMES[EFF_COUNT] = { "None", "Minimal", "Low", "Medium", "High", "Extra high", "Max" };
    return effort < EFF_COUNT ? NAMES[effort] : "Default";
}

const char* ui_mode_name(u8 mode) {
    static const char* const NAMES[PERM_MODE_COUNT] = { "Plan", "Ask", "Auto-edit", "Full" };
    return mode < PERM_MODE_COUNT ? NAMES[mode] : "?";
}

const char* ui_account_kind_name(u8 kind, u8 harness) {
    switch (kind) {
        case ACCT_API_KEY: return "API key";
        case ACCT_CHATGPT: return "ChatGPT sign-in";
        case ACCT_CLOUD: return "Cloud";
        case ACCT_HARNESS:
            return harness == HARNESS_CLAUDE ? "Claude Code" : harness == HARNESS_CODEX ? "Codex" : harness == HARNESS_AGY ? "Antigravity" : "Harness";
        default: return "?";
    }
}

// Full-width selectable with a color chip, the label and a dim detail drawn over it.
static bool chip_selectable(const char* label, const char* detail, u32 color, bool selected) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::Selectable("##item", selected);
    const f32 h = ImGui::GetTextLineHeight();
    const f32 chip = floorf(h * 0.72f), dy = floorf((h - chip) * 0.5f), gap = ImGui::GetStyle().ItemInnerSpacing.x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (color) dl->AddRectFilled(ImVec2(p.x, p.y + dy), ImVec2(p.x + chip, p.y + dy + chip), color, floorf(chip * 0.25f));
    const f32 x = p.x + (color ? chip + gap : 0.0f);
    dl->AddText(ImVec2(x, p.y), ImGui::GetColorU32(ImGuiCol_Text), label);
    if (detail && detail[0])
        dl->AddText(ImVec2(x + ImGui::CalcTextSize(label).x + gap * 2.0f, p.y), ImGui::GetColorU32(ui_col_dim()), detail);
    return clicked;
}

static bool account_items(u32* account, const char* none_label);

bool ui_account_combo(const char* id, u32* account, const char* none_label, f32 width) {
    const Account* cur = acct_find((const AcctTable*)&g_accounts, *account);
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    if (ui_combo_begin(id, nullptr, ImGuiComboFlags_HeightLarge)) {
        changed = account_items(account, none_label);
        ImGui::EndCombo();
    }
    // Custom preview (chip + label), submitted after EndCombo (ImGui 1.93).
    if (ImGui::BeginComboPreview()) {
        if (cur) {
            ui_chip(cur->color ? cur->color : ui_chip_preset(9));
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::TextUnformatted(cur->label[0] ? cur->label : "(unnamed)");
        } else {
            ImGui::TextUnformatted(*account ? "(removed account)" : none_label ? none_label : "");
        }
        ImGui::EndComboPreview();
    }
    return changed;
}

static bool account_items(u32* account, const char* none_label) {
    bool changed = false;
    if (none_label) {
        ImGui::PushID("none");
        if (chip_selectable(none_label, nullptr, 0, *account == 0)) {
            *account = 0;
            changed = true;
        }
        ImGui::PopID();
    }
    for (u32 i = 0; i < g_accounts.rows.count; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        char detail[96];
        snprintf(detail, sizeof(detail), "%s · %s", a->kind == ACCT_HARNESS ? "Harness" : ui_provider_name(a->provider),
                 ui_account_kind_name(a->kind, a->harness));
        ImGui::PushID((int)a->id);
        if (chip_selectable(a->label[0] ? a->label : "(unnamed)", detail, a->color ? a->color : ui_chip_preset(9), a->id == *account)) {
            *account = a->id;
            changed = true;
        }
        if (a->id == *account) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    if (!g_accounts.rows.count) ImGui::TextDisabled("No accounts yet.");
    return changed;
}

bool ui_model_combo(const char* id, u32 account, char* model, u32 cap, const char* follow_label, const char* inherited, f32 width) {
    static char s_other[96];
    CatalogEntry entries[CATALOG_MAX];
    const u32 n = catalog_models(account, entries, CATALOG_MAX);
    if (!inherited) inherited = "";
    const char* shown = model[0] ? model : inherited;
    const char* preview = shown;
    const char* inherited_name = inherited;
    for (u32 i = 0; i < n; ++i) {
        if (shown[0] && !strcmp(entries[i].caps->id, shown)) preview = entries[i].caps->name;
        if (inherited[0] && !strcmp(entries[i].caps->id, inherited)) inherited_name = entries[i].caps->name;
    }
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    if (!ui_combo_begin(id, preview, ImGuiComboFlags_HeightLarge)) return false;
    char err[256];
    const u8 st = catalog_state(account, err, sizeof(err));
    if (st == CAT_RUNNING) ImGui::TextDisabled("Loading the model list…");
    else if (st == CAT_FAILED) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24.0f);
        ImGui::TextColored(ui_col_warn(), "Model list: %s", err);
        ImGui::PopTextWrapPos();
    }
    for (u32 i = 0; i < n; ++i) {
        const ModelCaps* m = entries[i].caps;
        const bool sel = !strcmp(m->id, shown);
        ImGui::PushID((int)i);
        const bool table_only = st == CAT_OK && !entries[i].listed;
        if (table_only) ImGui::PushStyleColor(ImGuiCol_Text, ui_col_dim());
        if (chip_selectable(m->name, strcmp(m->name, m->id) ? m->id : nullptr, 0, sel)) {
            str_copy(model, cap, m->id);
            changed = true;
        }
        if (table_only) {
            ImGui::PopStyleColor();
            ImGui::SetItemTooltip("Not in this account's model list (no access, or not released yet).");
        }
        if (sel) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    if (!n) ImGui::TextDisabled(account ? "No known models for this account." : "Pick an account first.");
    ImGui::Separator();
    if (follow_label) {     // back to the inherited model: named, so the menu never says just "Default"
        char label[192];
        snprintf(label, sizeof(label), inherited_name[0] ? "%s (%s)" : "%s", follow_label, inherited_name);
        ImGui::PushID("follow");
        if (chip_selectable(label, nullptr, 0, !model[0])) {
            model[0] = 0;
            changed = true;
        }
        ImGui::PopID();
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
    if (ImGui::InputTextWithHint("##other", "Other model id, Enter", s_other, sizeof(s_other), ImGuiInputTextFlags_EnterReturnsTrue) &&
        s_other[0]) {
        str_copy(model, cap, s_other);
        s_other[0] = 0;
        changed = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndCombo();
    return changed;
}

bool ui_effort_combo(const char* id, u32 account, const char* model, u8* effort, const char* follow_label, u8 inherited, f32 width) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, account);
    ModelCaps scratch;
    const ModelCaps* m = a && ((model && model[0]) || a->kind == ACCT_HARNESS) ? sessui_effort_caps(a, model ? model : "", &scratch) : nullptr;
    const u8 mask = m ? m->effort_mask : (u8)((1u << EFF_COUNT) - 1);
    ImGui::SetNextItemWidth(width);
    if (m && !mask) {
        ImGui::BeginDisabled();
        if (ui_combo_begin(id, "No reasoning control")) ImGui::EndCombo();
        ImGui::EndDisabled();
        return false;
    }
    const u8 inh = m && inherited < EFF_COUNT ? model_effort(m, inherited) : inherited;    // clamped to the model
    const u8 shown = *effort != EFF_DEFAULT ? *effort : inh;
    const bool valid = shown < EFF_COUNT && (mask & effort_bit(shown));
    char preview[96];
    snprintf(preview, sizeof(preview), shown >= EFF_COUNT || valid ? "%s" : "%s (not accepted)", shown < EFF_COUNT ? ui_effort_name(shown) : "");
    bool changed = false;
    if (!ui_combo_begin(id, preview)) return false;
    for (u8 e = 0; e < EFF_COUNT; ++e) {
        if (!(mask & effort_bit(e))) continue;
        if (ImGui::Selectable(ui_effort_name(e), shown == e)) {
            *effort = e;
            changed = true;
        }
    }
    if (follow_label) {
        ImGui::Separator();
        char label[160];
        snprintf(label, sizeof(label), inh < EFF_COUNT ? "%s (%s)" : "%s", follow_label, inh < EFF_COUNT ? ui_effort_name(inh) : "");
        if (ImGui::Selectable(label, *effort == EFF_DEFAULT)) {
            *effort = EFF_DEFAULT;
            changed = true;
        }
    }
    ImGui::EndCombo();
    return changed;
}

bool ui_mode_combo(const char* id, char* mode, u32 cap, const char* none_label, f32 width) {
    u8 cur = PERM_MODE_COUNT;
    if (mode[0] && !perm_mode_parse(mode, &cur)) cur = PERM_MODE_COUNT;
    const char* preview = cur < PERM_MODE_COUNT ? ui_mode_name(cur) : mode[0] ? mode : none_label ? none_label : "";
    bool changed = false;
    ImGui::SetNextItemWidth(width);
    if (!ui_combo_begin(id, preview)) return false;
    if (none_label && ImGui::Selectable(none_label, !mode[0])) {
        mode[0] = 0;
        changed = true;
    }
    static const char* const HELP[PERM_MODE_COUNT] = {
        "Read-only: the agent can look but not change anything.",
        "File edits and commands ask first.",
        "File edits are free; commands ask first.",
        "Everything is allowed (deny rules still apply).",
    };
    for (u8 i = 0; i < PERM_MODE_COUNT; ++i) {
        if (ImGui::Selectable(ui_mode_name(i), cur == i)) {
            str_copy(mode, cap, perm_mode_name(i));
            changed = true;
        }
        ImGui::SetItemTooltip("%s", HELP[i]);
    }
    ImGui::EndCombo();
    return changed;
}
