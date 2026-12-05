// Composer slash commands, the running part (app/session_ui.h sessui_slash; parsing in session_ui_slash.cpp).
#include "agent/perm.h"
#include "app/model_catalog.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/session_ui_slash.h"
#include "app/state.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>

constexpr u32 SLASH_ARGS_MAX = CATALOG_MAX;
static u32 s_arg_accounts[SLASH_ARGS_MAX];      // account ids of the last account_args rows

static void arg_set(SlashArg* o, const char* value, const char* label, const char* hint, bool current) {
    str_copy(o->value, sizeof(o->value), value);
    str_copy(o->label, sizeof(o->label), label && label[0] ? label : value);
    str_copy(o->hint, sizeof(o->hint), hint ? hint : "");
    o->current = current;
}

static u32 model_args(const SessionSettings* st, SlashArg* out, u32 cap) {
    if (!acct_find((const AcctTable*)&g_accounts, st->account)) return 0;
    CatalogEntry e[CATALOG_MAX];
    const u32 n = catalog_models(st->account, e, CATALOG_MAX);
    u32 count = 0;
    for (u32 i = 0; i < n && count < cap; ++i) {
        const ModelCaps* c = e[i].caps;
        if (!c || !c->id) continue;
        const bool named = c->name && c->name[0] && strcmp(c->name, c->id);
        arg_set(&out[count++], c->id, named ? c->name : c->id, named ? c->id : "", !strcmp(c->id, st->model));
    }
    return count;
}

static u32 effort_args(const SessionSettings* st, SlashArg* out, u32 cap) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, st->account);
    if (!a || (!st->model[0] && a->kind != ACCT_HARNESS)) return 0;
    ModelCaps scratch;
    const ModelCaps* c = sessui_effort_caps(a, st->model, &scratch);
    u8 items[8];
    const u32 n = c ? sui_effort_items(c->effort_mask, items) : 0;
    u32 count = 0;
    for (u32 i = 0; i < n && count < cap; ++i)
        arg_set(&out[count++], effort_id(items[i]), sui_effort_label(items[i]), "", items[i] == st->effort);
    return count;
}

static u32 mode_args(const SessionSettings* st, SlashArg* out, u32 cap) {
    u32 count = 0;
    for (u8 m = 0; m < PERM_MODE_COUNT && count < cap; ++m) {
        const char* tip = sui_mode_tip(m);
        const char* colon = strchr(tip, ':');
        arg_set(&out[count++], perm_mode_name(m), sui_mode_label(m), colon ? colon + 2 : tip, m == st->mode);
    }
    return count;
}

// Enabled accounts. The value is the label, or the full title when another account has the same label.
static u32 account_args(const SessionSettings* st, SlashArg* out, u32 cap) {
    u32 count = 0;
    for (u32 i = 0; i < g_accounts.rows.count && count < cap; ++i) {
        const Account* a = &g_accounts.rows.data[i];
        if (a->flags & AF_DISABLED) continue;
        char title[96], usage[64];
        state_account_title(a, title, sizeof(title));
        sessui_account_usage(a, usage, sizeof(usage));
        bool shared = !a->label[0];
        for (u32 k = 0; k < g_accounts.rows.count && !shared; ++k) {
            const Account* b = &g_accounts.rows.data[k];
            shared = b != a && !(b->flags & AF_DISABLED) && str_ieq(b->label, a->label);
        }
        arg_set(&out[count], shared ? title : a->label, title, usage, a->id == st->account);
        s_arg_accounts[count++] = a->id;
    }
    return count;
}

u32 sessui_slash_args(AgentSession* s, u8 cmd, SlashArg* out, u32 cap) {
    if (!s) return 0;
    const SessionSettings st = sess_settings(s);
    switch (cmd) {
        case SLASH_ACCOUNT: return account_args(&st, out, cap);
        case SLASH_MODEL: return model_args(&st, out, cap);
        case SLASH_EFFORT: return effort_args(&st, out, cap);
        case SLASH_MODE: return mode_args(&st, out, cap);
        default: return 0;
    }
}

// "Unknown <what>: <arg>" / "<arg> fits more than one <what>", then up to a few of the choices.
static void flash_choices(const char* what, const char* arg, const SlashArg* args, u32 n, u32 fits) {
    char msg[256];
    if (fits > 1) snprintf(msg, sizeof(msg), "\"%s\" fits more than one %s:", arg, what);
    else snprintf(msg, sizeof(msg), "Unknown %s: %s. Choices:", what, arg);
    u32 shown = 0;
    for (u32 i = 0; i < n && shown < 6; ++i) {
        if (fits > 1 && !slash_arg_score(arg, &args[i])) continue;
        str_append(msg, sizeof(msg), shown++ ? ", " : " ");
        str_append(msg, sizeof(msg), args[i].value);
    }
    if (!shown) str_append(msg, sizeof(msg), " none");
    sessui_flash(msg, true);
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
    SlashArg args[SLASH_ARGS_MAX];
    const u32 n = model_args(&st, args, SLASH_ARGS_MAX);
    u32 fits = 0;
    const i32 pick = slash_arg_pick(arg, args, n, &fits);
    if (pick >= 0) {
        str_copy(st.model, sizeof(st.model), args[pick].value);
    } else {
        bool spaces = false;
        for (const char* p = arg; *p; ++p) spaces |= *p == ' ' || *p == '\t';
        if (fits > 1 || spaces) { flash_choices("model", arg, args, n, fits); return; }
        str_copy(st.model, sizeof(st.model), arg);      // an id the catalog doesn't list (yet)
    }
    ModelCaps scratch;
    const ModelCaps* ec = sessui_effort_caps(a, st.model, &scratch);
    if (ec && ec->effort_mask && st.effort != EFF_DEFAULT) st.effort = model_effort(ec, st.effort);
    state_settings_resolve(&st);
    sessui_queue_settings(s, &st);
    snprintf(msg, sizeof(msg), pick >= 0 ? "Model: %s" : "Model: %s (not in this account's list)", pick >= 0 ? args[pick].label : st.model);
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
    if (e == EFF_DEFAULT && arg[0]) {      // "h", "extra": the only level it fits
        SlashArg args[8];
        const i32 pick = slash_arg_pick(arg, args, effort_args(&st, args, 8), nullptr);
        if (pick >= 0) e = effort_from_id(args[pick].value);
    }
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

static void set_account(AgentSession* s, const char* arg) {
    SessionSettings st = sess_settings(s);
    const Account* old = acct_find((const AcctTable*)&g_accounts, st.account);
    char msg[256];
    SlashArg args[SLASH_ARGS_MAX];
    const u32 n = account_args(&st, args, SLASH_ARGS_MAX);
    if (!arg[0]) {
        char title[96] = "none";
        if (old) state_account_title(old, title, sizeof(title));
        snprintf(msg, sizeof(msg), "Account: %s. Usage: /account <name>", title);
        sessui_flash(msg, false);
        return;
    }
    u32 fits = 0;
    const i32 pick = slash_arg_pick(arg, args, n, &fits);
    const Account* a = pick >= 0 ? acct_find((const AcctTable*)&g_accounts, s_arg_accounts[pick]) : nullptr;
    if (!a) { flash_choices("account", arg, args, n, fits); return; }
    state_switch_account(&st, old, a);
    sessui_queue_settings(s, &st);
    snprintf(msg, sizeof(msg), "Account: %s", args[pick].label);
    sessui_flash(msg, false);
}

static void set_mode(AgentSession* s, const char* arg) {
    SessionSettings st = sess_settings(s);
    u8 mode;
    if (str_ieq(arg, "auto") || str_ieq(arg, "autoedit") || str_ieq(arg, "auto_edit")) arg = "auto-edit";
    SlashArg args[PERM_MODE_COUNT];
    const i32 pick = slash_arg_pick(arg, args, mode_args(&st, args, PERM_MODE_COUNT), nullptr);
    if (pick >= 0) arg = args[pick].value;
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

static void watch_pr(AgentSession* s, const char* arg, const char* cmd_name) {
    PrRef ref;
    if (!prwatch_parse_target(arg, &ref)) {
        const bool empty = !arg[0] || str_ieq(arg, "pr");
        char msg[160];
        if (empty) snprintf(msg, sizeof(msg), "Usage: /%s <pull request URL, owner/repo#12 or 12>", cmd_name);
        else str_copy(msg, sizeof(msg), "Not a pull request: use its github.com URL, owner/repo#12 or 12.");
        sessui_flash(msg, true);
        return;
    }
    sessui_queue_watch(s, arg);
}

static void review_pr(AgentSession* s, const char* arg) {
    PrRef ref;
    if (!prwatch_parse_review(arg, &ref, nullptr, 0)) {
        const bool empty = !arg[0] || str_ieq(arg, "pr");
        sessui_flash(empty ? "Usage: /review <pull request URL, owner/repo#12 or 12> [focus]"
                           : "Not a pull request: use its github.com URL, owner/repo#12 or 12.", true);
        return;
    }
    sessui_queue_review(s, arg);
}

bool sessui_slash(AgentSession* s, const char* text) {
    char arg[2048];
    const u8 cmd = slash_parse(text, arg, sizeof(arg));
    if (cmd == SLASH_NONE || !s) return false;
    switch (cmd) {
        case SLASH_COMPACT: sessui_queue_compact(s, arg); break;
        case SLASH_CLEAR: sessui_queue_clear(s); break;
        case SLASH_ACCOUNT: set_account(s, arg); break;
        case SLASH_MODEL: set_model(s, arg); break;
        case SLASH_EFFORT: set_effort(s, arg); break;
        case SLASH_MODE: set_mode(s, arg); break;
        case SLASH_RETRY: sessui_queue_retry(s); break;
        case SLASH_REWIND: chat_rewind_pick(); break;
        case SLASH_WATCH: watch_pr(s, arg, "watch"); break;
        case SLASH_FIX: watch_pr(s, arg, "fix"); break;
        case SLASH_REVIEW: review_pr(s, arg); break;
        default: return false;
    }
    return true;
}
