// Settings > Models: the model + effort new sessions start with, per provider / harness (g_config.model_defaults).
// Accounts with a model / effort of their own and project defaults win over these (state_account_defaults).
#include "app/model_catalog.h"
#include "app/session_ui.h"
#include "app/palette.h"
#include "app/settings_ui.h"
#include "app/state.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "imgui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr u8 SLOT_PROVIDER[MSLOT_COUNT] = { PROV_ANTHROPIC, PROV_OPENAI, PROV_GOOGLE, PROV_HARNESS, PROV_HARNESS, PROV_HARNESS };
constexpr u8 HARNESS_LEVELS = effort_bit(EFF_LOW) | effort_bit(EFF_MEDIUM) | effort_bit(EFF_HIGH) | effort_bit(EFF_XHIGH) | effort_bit(EFF_MAX);

struct ModelItem {
    const char* id;
    const char* name;
};

// An account of the slot (its model list / the agent's levels), preferring one shown in the chat.
const Account* slot_account(u8 slot) {
    const Account* any = nullptr;
    for (u32 i = 0; i < g_accounts.rows.count; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        if (state_model_slot(a) != slot) continue;
        if (!(a->flags & AF_DISABLED)) return a;
        if (!any) any = a;
    }
    return any;
}

// Models offered for the slot: the account's catalog, else the compiled-in table (API providers).
u32 slot_models(u8 slot, const Account* a, ModelItem* out, u32 cap) {
    u32 n = 0;
    if (a) {
        CatalogEntry e[CATALOG_MAX];
        const u32 k = catalog_models(a->id, e, CATALOG_MAX);
        for (u32 i = 0; i < k && n < cap; ++i)
            if (e[i].caps && e[i].caps->id) out[n++] = ModelItem{ e[i].caps->id, e[i].caps->name && e[i].caps->name[0] ? e[i].caps->name : e[i].caps->id };
        if (n) return n;
    }
    if (SLOT_PROVIDER[slot] == PROV_HARNESS) return 0;
    const ModelCaps* rows[CATALOG_MAX];
    const u32 k = model_list(SLOT_PROVIDER[slot], rows, CATALOG_MAX);
    for (u32 i = 0; i < k && n < cap; ++i) out[n++] = ModelItem{ rows[i]->id, rows[i]->name };
    return n;
}

const char* item_name(const ModelItem* items, u32 n, const char* id) {
    for (u32 i = 0; i < n; ++i)
        if (!strcmp(items[i].id, id)) return items[i].name;
    return id;
}

// Levels the slot's model takes: the table / the agent's advertised ones; a harness not seen yet: the usual set.
u8 slot_levels(u8 slot, const Account* a, const char* model, u8* model_default) {
    ModelCaps scratch;
    const ModelCaps* c = nullptr;
    if (a) c = sessui_effort_caps(a, model, &scratch);
    else if (SLOT_PROVIDER[slot] != PROV_HARNESS) c = model_caps(SLOT_PROVIDER[slot], model, &scratch);
    *model_default = c && c->effort_default < EFF_COUNT ? c->effort_default : (u8)EFF_HIGH;
    if (c && c->effort_mask) return c->effort_mask;
    return SLOT_PROVIDER[slot] == PROV_HARNESS ? HARNESS_LEVELS : 0;
}

bool model_combo(u8 slot, const Account* a, ModelDefault* md, f32 w) {
    static ModelItem items[CATALOG_MAX];
    static char s_other[MSLOT_COUNT][96];
    const u32 n = slot_models(slot, a, items, CATALOG_MAX);
    const bool harness = SLOT_PROVIDER[slot] == PROV_HARNESS;
    char preview[160];
    if (md->model[0]) str_copy(preview, sizeof(preview), item_name(items, n, md->model));
    else if (n) snprintf(preview, sizeof(preview), harness ? "The agent's current model (%s)" : "First listed (%s)", items[0].name);
    else str_copy(preview, sizeof(preview), harness ? "The agent's current model" : "First listed model");
    bool changed = false;
    ImGui::SetNextItemWidth(w);
    if (!ui_combo_begin("##model", preview, ImGuiComboFlags_HeightLarge)) return false;
    for (u32 i = 0; i < n; ++i) {
        ImGui::PushID((int)i);
        const bool sel = !strcmp(items[i].id, md->model);
        char label[200];
        snprintf(label, sizeof(label), strcmp(items[i].name, items[i].id) ? "%s  \xC2\xB7  %s" : "%s", items[i].name, items[i].id);
        if (ui_selectable(label, sel)) {
            str_copy(md->model, sizeof(md->model), items[i].id);
            changed = true;
        }
        if (sel) ImGui::SetItemDefaultFocus();
        ImGui::PopID();
    }
    if (!n) ImGui::TextDisabled(harness ? "The agent lists its models once a session of such an account has started." : "No known models.");
    ImGui::Separator();
    if (harness && ui_selectable("The agent's current model", !md->model[0])) {
        md->model[0] = 0;
        changed = true;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
    if (ImGui::InputTextWithHint("##other", "Other model id, Enter", s_other[slot], sizeof(s_other[slot]), ImGuiInputTextFlags_EnterReturnsTrue) &&
        s_other[slot][0]) {
        str_copy(md->model, sizeof(md->model), s_other[slot]);
        s_other[slot][0] = 0;
        changed = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndCombo();
    return changed;
}

bool effort_combo(u8 slot, const Account* a, ModelDefault* md, f32 w) {
    char model[96];
    str_copy(model, sizeof(model), md->model);
    if (!model[0] && a) {
        CatalogEntry e[1];
        if (catalog_models(a->id, e, 1) && e[0].caps && e[0].caps->id) str_copy(model, sizeof(model), e[0].caps->id);
    }
    u8 model_default = EFF_HIGH;
    const u8 mask = slot_levels(slot, a, model, &model_default);
    ImGui::SetNextItemWidth(w);
    if (!mask) {
        ImGui::BeginDisabled();
        if (ui_combo_begin("##effort", "No reasoning control")) ImGui::EndCombo();
        ImGui::EndDisabled();
        return false;
    }
    const bool valid = md->effort < EFF_COUNT && (mask & effort_bit(md->effort));
    ModelCaps levels = {};
    levels.effort_mask = mask;
    char preview[96];
    snprintf(preview, sizeof(preview), valid ? "%s" : "%s \xE2\x86\x92 %s", ui_effort_name(md->effort), ui_effort_name(model_effort(&levels, md->effort)));
    bool changed = false;
    if (!ui_combo_begin("##effort", preview)) return false;
    for (u8 e = 0; e < EFF_COUNT; ++e) {
        if (!(mask & effort_bit(e))) continue;
        if (ui_selectable(ui_effort_name(e), md->effort == e)) {
            md->effort = e;
            changed = true;
        }
        if (e == model_default && ImGui::IsItemHovered()) ui_tooltip("The model's own default level");
    }
    ImGui::EndCombo();
    return changed;
}

}  // namespace

void settings_draw_models() {
    const f32 label_w = settings_label_w();
    const f32 sp = ImGui::GetStyle().ItemSpacing.x;
    const f32 total = ui_field_w(label_w, 26.0f);
    const f32 reset_w = ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const f32 effort_w = floorf(ImGui::GetFontSize() * 7.5f);
    const f32 model_w = fmaxf(ImGui::GetFontSize() * 8.0f, total - effort_w - reset_w - sp * 2.0f);
    ui_separator_text("Default model and effort for new sessions");
    for (u8 slot = 0; slot < MSLOT_COUNT; ++slot) {
        if (slot == MSLOT_CLAUDE_CODE) ui_separator_text("Harness agents");
        ImGui::PushID(slot);
        ModelDefault* md = &g_config.model_defaults[slot];
        const Account* a = slot_account(slot);
        ui_row_label(config_slot_name(slot), label_w);
        bool changed = model_combo(slot, a, md, model_w);
        ImGui::SameLine();
        changed |= effort_combo(slot, a, md, effort_w);
        ModelDefault builtin;
        config_slot_builtin(slot, &builtin);
        ImGui::SameLine();
        ImGui::BeginDisabled(!strcmp(builtin.model, md->model) && builtin.effort == md->effort);
        if (ImGui::Button("Reset")) {
            *md = builtin;
            changed = true;
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            char tip[200];
            snprintf(tip, sizeof(tip), "Back to %s \xC2\xB7 %s", builtin.model[0] ? builtin.model : "the agent's current model", ui_effort_name(builtin.effort));
            ui_tooltip("%s", tip);
        }
        if (changed) state_config_changed();
        ImGui::PopID();
    }
    ui_row_indent(label_w);
    ui_hint("Used for accounts without a model / effort of their own. A project's defaults come first, then the account's, then "
            "these. Each session can change them in the chat.");
}

// Palette: a row per provider / harness slot ("Default model: Anthropic").
static void run_slot(const PaletteItem* it) { settings_ui_jump(SET_MODELS, it->b); }

PALETTE_SOURCE(settings_models_palette) {
    for (u8 slot = 0; slot < MSLOT_COUNT; ++slot) {
        char label[96];
        snprintf(label, sizeof(label), "Default model: %s", config_slot_name(slot));
        PaletteItem* it = palette_add(out, PAL_SETTING, label, run_slot);
        if (!it) return;
        str_copy(it->detail, sizeof(it->detail), "Settings \xE2\x80\xBA Models");
        str_copy(it->b, sizeof(it->b), config_slot_name(slot));
        it->keywords = "effort reasoning new sessions";
    }
}
