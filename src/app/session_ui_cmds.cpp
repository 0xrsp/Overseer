// Composer slash commands, the running part (app/session_ui.h sessui_slash; parsing in session_ui_slash.cpp).
#include "app/model_catalog.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/session_ui_slash.h"
#include "app/state.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

static bool ieq_prefix(const char* s, const char* prefix) {
    for (; *prefix; ++s, ++prefix) {
        const char a = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        const char b = *prefix >= 'A' && *prefix <= 'Z' ? (char)(*prefix + 32) : *prefix;
        if (a != b) return false;
    }
    return true;
}

// Model by id or display name (case-insensitive), else a unique prefix of either. Null when none / ambiguous.
static const ModelCaps* find_model(u32 account, const char* q) {
    CatalogEntry e[CATALOG_MAX];
    const u32 n = catalog_models(account, e, CATALOG_MAX);
    const ModelCaps* prefix = nullptr;
    u32 prefixes = 0;
    for (u32 i = 0; i < n; ++i) {
        const ModelCaps* c = e[i].caps;
        if (!c || !c->id) continue;
        if (str_ieq(c->id, q) || (c->name && str_ieq(c->name, q))) return c;
        if (ieq_prefix(c->id, q) || (c->name && ieq_prefix(c->name, q))) {
            prefix = c;
            ++prefixes;
        }
    }
    return prefixes == 1 ? prefix : nullptr;
}

static void set_model(AgentSession* s, const char* arg) {
    SessionSettings st = sess_settings(s);
    const Account* a = acct_find((const AcctTable*)&g_accounts, st.account);
    char msg[256];
    if (!a) { sessui_flash("Pick an account for this session first.", true); return; }
    char def_model[96];
    u8 def_effort;
    state_account_defaults(a, def_model, sizeof(def_model), &def_effort);
    if (!arg[0]) {
        const char* cur = st.model[0] ? st.model : def_model;
        snprintf(msg, sizeof(msg), "Model: %s. Usage: /model <id or name>", cur[0] ? sessui_model_name(a->provider, a->id, cur) : "(not known yet)");
        sessui_flash(msg, false);
        return;
    }
    if (str_ieq(arg, "default") && def_model[0]) arg = def_model;    // the Settings → Models choice, by name
    const ModelCaps* c = find_model(a->id, arg);
    if (c) {
        str_copy(st.model, sizeof(st.model), c->id);
    } else {
        for (const char* p = arg; *p; ++p)
            if (*p == ' ' || *p == '\t') { snprintf(msg, sizeof(msg), "Unknown model: %s", arg); sessui_flash(msg, true); return; }
        str_copy(st.model, sizeof(st.model), arg);      // an id the catalog doesn't list (yet)
    }
    ModelCaps scratch;
    const ModelCaps* ec = sessui_effort_caps(a, st.model, &scratch);
    if (ec && ec->effort_mask && st.effort != EFF_DEFAULT) st.effort = model_effort(ec, st.effort);
    state_settings_resolve(&st);
    sessui_queue_settings(s, &st);
    snprintf(msg, sizeof(msg), c ? "Model: %s" : "Model: %s (not in this account's list)", c && c->name ? c->name : st.model);
    sessui_flash(msg, false);
}

static void set_effort(AgentSession* s, const char* arg) {
    SessionSettings st = sess_settings(s);
    const Account* a = acct_find((const AcctTable*)&g_accounts, st.account);
    char msg[256];
    if (!a || (!st.model[0] && a->kind != ACCT_HARNESS)) { sessui_flash("Pick an account and a model first.", true); return; }
    ModelCaps scratch;
    const ModelCaps* c = sessui_effort_caps(a, st.model, &scratch);
    u8 e = effort_from_id(arg);
    if (str_ieq(arg, "default")) {      // the Settings → Models level for this account, clamped to the model
        SessionSettings d = st;
        d.effort = EFF_DEFAULT;
        state_settings_resolve(&d);
        e = d.effort;
    }
    if (e == EFF_DEFAULT && (str_ieq(arg, "extra high") || str_ieq(arg, "extra-high"))) e = EFF_XHIGH;
    if (e == EFF_DEFAULT || !(c->effort_mask & effort_bit(e))) {
        u8 items[8];
        const u32 n = sui_effort_items(c->effort_mask, items);
        snprintf(msg, sizeof(msg), "%s%s. Levels for this model:", arg[0] ? "Unknown effort: " : "Usage: /effort <level>", arg[0] ? arg : "");
        for (u32 i = 0; i < n; ++i) {
            str_append(msg, sizeof(msg), i ? ", " : " ");
            str_append(msg, sizeof(msg), effort_id(items[i]));
        }
        if (!n) str_append(msg, sizeof(msg), " none known");
        sessui_flash(msg, true);
        return;
    }
    st.effort = e;
    sessui_queue_settings(s, &st);
    snprintf(msg, sizeof(msg), "Effort: %s", sui_effort_label(e));
    sessui_flash(msg, false);
}

static void set_mode(AgentSession* s, const char* arg) {
    SessionSettings st = sess_settings(s);
    u8 mode;
    if (str_ieq(arg, "auto") || str_ieq(arg, "autoedit") || str_ieq(arg, "auto_edit")) arg = "auto-edit";
    if (!perm_mode_parse(arg, &mode)) {
        sessui_flash(arg[0] ? "Unknown mode: use plan, ask, auto-edit or full." : "Usage: /mode <plan|ask|auto-edit|full>", true);
        return;
    }
    st.mode = mode;
    sessui_queue_settings(s, &st);
    char msg[160];
    snprintf(msg, sizeof(msg), "Mode: %s", sui_mode_label(mode));
    sessui_flash(msg, false);
}

bool sessui_slash(AgentSession* s, const char* text) {
    char arg[2048];
    const u8 cmd = slash_parse(text, arg, sizeof(arg));
    if (cmd == SLASH_NONE || !s) return false;
    switch (cmd) {
        case SLASH_COMPACT: sessui_queue_compact(s, arg); break;
        case SLASH_CLEAR: sessui_queue_clear(s); break;
        case SLASH_MODEL: set_model(s, arg); break;
        case SLASH_EFFORT: set_effort(s, arg); break;
        case SLASH_MODE: set_mode(s, arg); break;
        case SLASH_RETRY: sessui_queue_retry(s); break;
        case SLASH_REWIND: chat_rewind_pick(); break;
        default: return false;
    }
    return true;
}
