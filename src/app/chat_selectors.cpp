// Composer selectors for the active session (app/chat_internal.h): [account] [model] [effort] [mode], rebuilt each
// frame from the session settings, the accounts table and the model catalog; picks become sess_set_settings calls.
#include "app/chat_internal.h"
#include "app/harness_ui.h"
#include "app/model_catalog.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "app/windows.h"
#include "core/str.h"
#include "text/usage_fmt.h"
#include <stdio.h>
#include <string.h>

static const char* const HARNESS_NAMES[HARNESS_COUNT] = { "", "Claude Code", "Codex", "Antigravity" };

static u32 s_acct_ids[CHAT_SEL_ITEMS];      // per account item (0 = placeholder / "Add account…")
static u32 s_acct_add = ~0u;                // index of "Add account…"
static char s_model_ids[CHAT_SEL_ITEMS][96];
static u8 s_efforts[CHAT_SEL_ITEMS];

static const Account* account(u32 id) { return acct_find((const AcctTable*)&g_accounts, id); }

static void fill_accounts(ChatSelector* sel, u32 current) {
    sel->count = 0;
    sel->selected = 0;
    bool found = false;
    for (u32 i = 0; i < g_accounts.rows.count && sel->count + 2 < CHAT_SEL_ITEMS; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        if (a->flags & AF_DISABLED) continue;
        const char* kind = a->kind == ACCT_HARNESS && a->harness < HARNESS_COUNT ? HARNESS_NAMES[a->harness] : sui_provider_label(a->provider);
        snprintf(sel->labels[sel->count], CHAT_SEL_LABEL, "%s \xC2\xB7 %s", a->label[0] ? a->label : "Account", kind);
        sel->enabled[sel->count] = true;
        sel->tips[sel->count] = nullptr;
        sessui_account_usage(a, sel->hints[sel->count], sizeof(sel->hints[0]));
        if (a->id == current) {
            sel->selected = sel->count;
            found = true;
        }
        s_acct_ids[sel->count++] = a->id;
    }
    if (!found) {       // no / removed account: a placeholder first
        memmove(&sel->labels[1], &sel->labels[0], sizeof(sel->labels[0]) * sel->count);
        memmove(&sel->enabled[1], &sel->enabled[0], sizeof(sel->enabled[0]) * sel->count);
        memmove(&sel->hints[1], &sel->hints[0], sizeof(sel->hints[0]) * sel->count);
        memmove(&s_acct_ids[1], &s_acct_ids[0], sizeof(s_acct_ids[0]) * sel->count);
        sel->hints[0][0] = 0;
        str_copy(sel->labels[0], CHAT_SEL_LABEL, "Choose an account");
        sel->enabled[0] = false;
        sel->tips[0] = nullptr;
        s_acct_ids[0] = 0;
        ++sel->count;
        sel->selected = 0;
    }
    s_acct_add = sel->count;
    str_copy(sel->labels[sel->count], CHAT_SEL_LABEL, "Add account\xE2\x80\xA6");
    sel->enabled[sel->count] = true;
    sel->tips[sel->count] = nullptr;
    s_acct_ids[sel->count++] = 0;
    str_copy(sel->tooltip, sizeof(sel->tooltip), "Account for this session");
    sel->hidden = false;
}

static void fill_models(ChatSelector* sel, const Account* a, const char* current) {
    sel->count = 0;
    sel->selected = 0;
    sel->hidden = !a;
    if (!a) return;
    CatalogEntry entries[CATALOG_MAX];
    const u32 n = catalog_models(a->id, entries, CATALOG_MAX);
    bool found = false;
    for (u32 i = 0; i < n && sel->count + 1 < CHAT_SEL_ITEMS; ++i) {
        const ModelCaps* c = entries[i].caps;
        if (!c || !c->id) continue;
        str_copy(sel->labels[sel->count], CHAT_SEL_LABEL, c->name && c->name[0] ? c->name : c->id);
        sel->enabled[sel->count] = true;
        sel->tips[sel->count] = nullptr;
        str_copy(s_model_ids[sel->count], sizeof(s_model_ids[0]), c->id);
        if (!strcmp(c->id, current)) {
            sel->selected = sel->count;
            found = true;
        }
        ++sel->count;
    }
    if (!found && current[0]) {     // a model the catalog doesn't list (yet)
        str_copy(sel->labels[sel->count], CHAT_SEL_LABEL, current);
        sel->enabled[sel->count] = true;
        sel->tips[sel->count] = nullptr;
        str_copy(s_model_ids[sel->count], sizeof(s_model_ids[0]), current);
        sel->selected = sel->count++;
    }
    sel->hidden = sel->count == 0;
    str_copy(sel->tooltip, sizeof(sel->tooltip), "Model");
}

// `agent_effort`: the harness agent's current thought level in this session ("" unknown / not connected).
static void fill_effort(ChatSelector* sel, const Account* a, const char* model, u8 current, const char* agent_effort) {
    sel->count = 0;
    sel->selected = 0;
    ModelCaps scratch;
    const ModelCaps* c = a && (a->kind == ACCT_HARNESS || model[0]) ? sessui_effort_caps(a, model, &scratch) : nullptr;
    sel->hidden = !c || c->effort_kind == EK_NONE || !c->effort_mask;
    if (sel->hidden) return;
    if (a->kind == ACCT_HARNESS) {
        // "Default" leaves the level to the agent: name the agent, and its current level when it reports one.
        char level[64] = "";
        if (agent_effort && agent_effort[0]) catalog_harness_effort_name(a->id, agent_effort, level, sizeof(level));
        const char* vendor = a->harness < HARNESS_COUNT && HARNESS_NAMES[a->harness][0] ? HARNESS_NAMES[a->harness] : "The agent";
        ufmt_effort_default(vendor, level, nullptr, sel->labels[0], CHAT_SEL_LABEL);
        sel->tips[0] = "The agent picks the effort itself (its own settings / defaults for the model)";
    } else {
        ufmt_effort_default(nullptr, nullptr, sui_effort_label(c->effort_default), sel->labels[0], CHAT_SEL_LABEL);
        sel->tips[0] = "The model's default effort";
    }
    sel->enabled[0] = true;
    s_efforts[0] = EFF_DEFAULT;
    sel->count = 1;
    u8 items[8];
    const u32 n = sui_effort_items(c->effort_mask, items);
    for (u32 i = 0; i < n; ++i) {
        str_copy(sel->labels[sel->count], CHAT_SEL_LABEL, sui_effort_label(items[i]));
        sel->enabled[sel->count] = true;
        sel->tips[sel->count] = nullptr;
        s_efforts[sel->count] = items[i];
        if (items[i] == current) sel->selected = sel->count;
        ++sel->count;
    }
    str_copy(sel->tooltip, sizeof(sel->tooltip), "Reasoning effort: more thinks longer and costs more");
}

static void fill_mode(ChatSelector* sel, u8 current) {
    for (u8 m = 0; m < PERM_MODE_COUNT; ++m) {
        str_copy(sel->labels[m], CHAT_SEL_LABEL, sui_mode_label(m));
        sel->enabled[m] = true;
        sel->tips[m] = sui_mode_tip(m);
    }
    sel->count = PERM_MODE_COUNT;
    sel->selected = current < PERM_MODE_COUNT ? current : PERM_ASK;
    sel->hidden = false;
    str_copy(sel->tooltip, sizeof(sel->tooltip), "Permission mode: what the agent may do without asking");
}

// First model for an account: its default, else the catalog's best.
static void default_model(const Account* a, char* out, u32 cap) {
    if (a->model[0]) {
        str_copy(out, cap, a->model);
        return;
    }
    CatalogEntry e[1];
    if (catalog_models(a->id, e, 1) && e[0].caps && e[0].caps->id) str_copy(out, cap, e[0].caps->id);
}

void chat_selectors_begin(AgentSession* s) {
    ChatComposerModel* m = chat_composer_model();
    SessionSettings st = sess_settings(s);
    const Account* a = account(st.account);
    if (!a) {       // no (usable) account yet: take the first enabled one, applied after this frame
        for (u32 i = 0; i < g_accounts.rows.count && !a; ++i)
            if (!(g_accounts.rows.data[i].flags & AF_DISABLED)) a = &g_accounts.rows.data[i];
        if (a) {
            st.account = a->id;
            if (!st.model[0] || !model_find(a->provider, st.model)) default_model(a, st.model, sizeof(st.model));
            sessui_queue_settings(s, &st);
        }
    }
    for (u32 k = 0; k < CHAT_SEL_COUNT; ++k) memset(m->sel[k].hints, 0, sizeof(m->sel[k].hints));
    sessui_usage_demo();
    fill_accounts(&m->sel[CHAT_SEL_ACCOUNT], st.account);
    fill_models(&m->sel[CHAT_SEL_MODEL], a, st.model);
    const SessStatus* ss = s ? sess_status(s) : nullptr;    // read-locked by the chat panel
    fill_effort(&m->sel[CHAT_SEL_EFFORT], a, st.model, st.effort, ss ? ss->agent_effort : "");
    fill_mode(&m->sel[CHAT_SEL_MODE], st.mode);
    for (u32 k = 0; k < CHAT_SEL_COUNT; ++k) m->sel[k].changed = false;
    m->input_disabled = false;
    m->placeholder[0] = 0;
    if (!a) str_copy(m->placeholder, sizeof(m->placeholder), "Choose an account below to start");
}

void chat_selectors_end(AgentSession* s) {
    ChatComposerModel* m = chat_composer_model();
    SessionSettings st = sess_settings(s);
    bool changed = false;
    ChatSelector* acc = &m->sel[CHAT_SEL_ACCOUNT];
    if (acc->changed && acc->selected < acc->count) {
        if (acc->selected == s_acct_add) {
            accounts_ui_open();
        } else if (const Account* a = account(s_acct_ids[acc->selected])) {
            const Account* old = account(st.account);
            st.account = a->id;
            if (!old || old->provider != a->provider || !st.model[0]) default_model(a, st.model, sizeof(st.model));
            if (a->effort != EFF_DEFAULT && (!old || old->provider != a->provider)) st.effort = a->effort;
            changed = true;
        }
    }
    ChatSelector* mod = &m->sel[CHAT_SEL_MODEL];
    if (mod->changed && mod->selected < mod->count) {
        str_copy(st.model, sizeof(st.model), s_model_ids[mod->selected]);
        changed = true;
    }
    ChatSelector* eff = &m->sel[CHAT_SEL_EFFORT];
    if (eff->changed && eff->selected < eff->count) {
        st.effort = s_efforts[eff->selected];
        changed = true;
    }
    ChatSelector* mode = &m->sel[CHAT_SEL_MODE];
    if (mode->changed && mode->selected < PERM_MODE_COUNT) {
        st.mode = (u8)mode->selected;
        changed = true;
    }
    for (u32 k = 0; k < CHAT_SEL_COUNT; ++k) m->sel[k].changed = false;
    if (!changed) return;
    if (const Account* a = account(st.account)) {       // keep the effort valid for the (new) model
        // Harness accounts: the agent's advertised levels (model_caps knows no harness model: its empty mask
        // turned every pick back into Default).
        ModelCaps scratch;
        if (st.model[0] || a->kind == ACCT_HARNESS) st.effort = model_effort(sessui_effort_caps(a, st.model, &scratch), st.effort);
    }
    sessui_queue_settings(s, &st);
}
