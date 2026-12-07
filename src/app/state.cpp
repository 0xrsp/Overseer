// GUI process state (app/state.h): load at start, debounced saves, open sessions, turn contexts.
#include "app/state.h"
#include "agent/gitbash.h"
#include "app/ade_mcp.h"
#include "app/app.h"
#include "app/cef_browser.h"
#include "app/chat_view.h"
#include "app/model_catalog.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/settings_ui.h"
#include "acct/usage.h"
#include "mcp/hub.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "project/paths.h"
#include "project/prompt.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Config g_config;
AcctTable g_accounts;
ProjectTable g_projects;
AppSessions g_sessions = { {}, 0, -1 };

static f64 s_save_config_at, s_save_accounts_at, s_save_projects_at;    // 0 = clean

static void mark(f64* at) {
    *at = timer_now() + 1.0;
    app_wake_in(1.05);
}

void state_config_changed() { mark(&s_save_config_at); }
void state_accounts_changed() { mark(&s_save_accounts_at); }
void state_projects_changed() { mark(&s_save_projects_at); }

static void save_due(bool force) {
    const f64 now = timer_now();
    auto due = [&](f64* at) {
        if (*at == 0.0 || (!force && now < *at)) return false;
        *at = 0.0;
        return true;
    };
    if (g_args.ini_none) {      // scripted / scratch runs: never write the user's settings
        s_save_config_at = s_save_accounts_at = s_save_projects_at = 0.0;
        return;
    }
    if (due(&s_save_config_at)) config_save(&g_config);
    if (due(&s_save_accounts_at)) acct_save(&g_accounts);
    if (due(&s_save_projects_at)) projects_save(&g_projects);
}

APP_HOOK(state_init, HOOK_INIT) {
    config_load(&g_config);
    acct_load(&g_accounts);
    projects_load(&g_projects);
    usage_load();
    agent_set_wake(app_wake);
    // MCP servers from the settings (user-configured; started in the background, tools join new sessions).
    mcp_hub_init(nullptr, 0);
    mcp_hub_configure(g_config.mcp, g_config.mcp_count, nullptr, true);
}

void state_mcp_changed() { mcp_hub_configure(g_config.mcp, g_config.mcp_count, nullptr, true); }

static f64 s_usage_save_at;

static void drop_left_blank();
static bool session_blank(const OpenSession* o);

// Harness agents hold ~0.5-0.8 GB each while their chat is open: chats nobody uses give that back
// (sess_release_agent; the next prompt starts the agent again). Archived chats soon after they went quiet.
static void release_idle_agents(f64 now) {
    constexpr u32 IDLE_MS = 30 * 60 * 1000, ARCHIVED_IDLE_MS = 60 * 1000;
    static f64 s_next;
    if (now < s_next) return;
    s_next = now + 30.0;
    for (u32 i = 0; i < g_sessions.count; ++i) {
        AgentSession* s = g_sessions.open[i].s;
        sess_lock_read(s);
        const bool archived = sess_header(s)->flags & SESSION_ARCHIVED;
        sess_unlock_read(s);
        sess_release_agent(s, archived ? ARCHIVED_IDLE_MS : IDLE_MS);
    }
}

// A background session that still has work: a turn (or queued messages), or tasks it was archived keeping.
static bool still_working(const OpenSession* o) { return sess_busy(o->s) || (o->keep_tasks && sess_bg_running(o->s)); }

// Sessions whose tab was closed during a turn are closed once the turn (and what was queued after it) ended; those
// archived keeping their background tasks once these ended too.
static void close_finished_background() {
    for (i32 i = (i32)g_sessions.count - 1; i >= 0; --i)
        if (g_sessions.open[i].background && !still_working(&g_sessions.open[i])) state_close_session(i);
}

APP_HOOK(state_frame, HOOK_FRAME) {
    save_due(false);
    drop_left_blank();
    close_finished_background();
    release_idle_agents(timer_now());
    // Usage counters are added by session workers; persist them every minute or so (data dir, not settings).
    const f64 now = timer_now();
    if (s_usage_save_at == 0.0) s_usage_save_at = now + 60.0;
    else if (now >= s_usage_save_at) {
        usage_save();
        s_usage_save_at = now + 60.0;
    }
}

namespace {
struct ExitClose {
    OpenSession o;
    bool blank;
};
}  // namespace

static ExitClose s_exit_close[APP_SESSIONS_MAX];

// Process exit, one per open session, all at once: stops its turn, waits for its worker, gives a harness agent its
// grace to exit and persists the header (sess_close); a blank chat's file goes.
static void exit_close_session(void* p) {
    const ExitClose* e = (const ExitClose*)p;
    sess_close(e->o.s);
    if (e->blank) session_delete(e->o.project, e->o.id);
}

static void exit_hub_shutdown(void*) { mcp_hub_shutdown(); }

APP_HOOK(state_shutdown, HOOK_SHUTDOWN) {
    save_due(true);
    usage_save();
    for (u32 i = 0; i < g_sessions.count; ++i) {
        s_exit_close[i] = { g_sessions.open[i], session_blank(&g_sessions.open[i]) };
        app_exit_work(exit_close_session, &s_exit_close[i]);
    }
    g_sessions.count = 0;
    g_sessions.active = -1;
    app_exit_work(exit_hub_shutdown, nullptr);
}

AgentSession* state_active_session() {
    return g_sessions.active >= 0 && (u32)g_sessions.active < g_sessions.count ? g_sessions.open[g_sessions.active].s : nullptr;
}

static AgentSession* add_open(AgentSession* s, const char* project_id, bool activate = true) {
    if (!s) return nullptr;
    if (g_sessions.count == APP_SESSIONS_MAX) {
        sess_close(s);
        return nullptr;
    }
    OpenSession* o = &g_sessions.open[g_sessions.count];
    o->s = s;
    str_copy(o->project, sizeof(o->project), project_id);
    str_copy(o->id, sizeof(o->id), sess_header(s)->id);
    o->background = o->keep_tasks = false;
    if (activate || g_sessions.active < 0) g_sessions.active = (i32)g_sessions.count;
    ++g_sessions.count;
    return s;
}

AgentSession* state_open_session(const char* project_id, const char* session_id, bool activate) {
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (!strcmp(g_sessions.open[i].project, project_id) && !strcmp(g_sessions.open[i].id, session_id)) {
            if (activate) {
                g_sessions.open[i].background = g_sessions.open[i].keep_tasks = false;
                g_sessions.active = (i32)i;
            }
            return g_sessions.open[i].s;
        }
    if (g_sessions.count == APP_SESSIONS_MAX) return nullptr;
    return add_open(sess_open(project_id, session_id), project_id, activate);
}

u8 state_model_slot(const Account* a) {
    if (!a) return MSLOT_COUNT;
    if (a->kind == ACCT_HARNESS)
        return a->harness == HARNESS_CLAUDE ? MSLOT_CLAUDE_CODE : a->harness == HARNESS_CODEX ? MSLOT_CODEX : a->harness == HARNESS_AGY ? MSLOT_AGY : MSLOT_COUNT;
    switch (a->provider) {
        case PROV_ANTHROPIC: return MSLOT_ANTHROPIC;
        case PROV_OPENAI: return MSLOT_OPENAI;
        case PROV_GOOGLE: return MSLOT_GOOGLE;
        default: return MSLOT_COUNT;
    }
}

void state_switch_account(SessionSettings* st, const Account* old, const Account* a) {
    st->account = a->id;
    if (!old || state_model_slot(old) != state_model_slot(a) || old->provider != a->provider) {
        st->model[0] = 0;
        st->effort = EFF_DEFAULT;
    }
    state_settings_resolve(st);
}

void state_account_title(const Account* a, char* out, u32 cap) {
    static const char* const HARNESS_NAMES[HARNESS_COUNT] = { "", "Claude Code", "Codex", "Antigravity" };
    const char* kind = a->kind == ACCT_HARNESS && a->harness < HARNESS_COUNT ? HARNESS_NAMES[a->harness] : sui_provider_label(a->provider);
    const char* label = a->label[0] ? a->label : "Account";
    if (!kind[0] || !_stricmp(label, kind)) str_copy(out, cap, label);
    else snprintf(out, cap, "%s \xC2\xB7 %s", label, kind);
}

// Effort for `model` on `a`: `want` clamped to the model's levels; EFF_DEFAULT only when the model has no
// reasoning control (or a harness whose levels aren't known yet and `want` is EFF_DEFAULT).
static u8 effort_for(const Account* a, const char* model, u8 want) {
    ModelCaps scratch;
    const ModelCaps* c = sessui_effort_caps(a, model, &scratch);
    if (!c || !c->effort_mask) return a->kind == ACCT_HARNESS ? want : (u8)EFF_DEFAULT;
    if (want == EFF_DEFAULT) want = c->effort_default < EFF_COUNT ? c->effort_default : (u8)EFF_HIGH;
    return model_effort(c, want);
}

void state_account_defaults(const Account* a, char* model, u32 cap, u8* effort) {
    model[0] = 0;
    *effort = EFF_DEFAULT;
    if (!a) return;
    const u8 slot = state_model_slot(a);
    const ModelDefault* md = slot < MSLOT_COUNT ? &g_config.model_defaults[slot] : nullptr;
    if (a->kind != ACCT_HARNESS && a->model[0]) str_copy(model, cap, a->model);
    else if (md && md->model[0]) str_copy(model, cap, md->model);
    if (!model[0]) {        // the first model the account offers (harness: the agent's current one)
        CatalogEntry e[1];
        if (catalog_models(a->id, e, 1) && e[0].caps && e[0].caps->id) str_copy(model, cap, e[0].caps->id);
    }
    const u8 want = a->kind != ACCT_HARNESS && a->effort != EFF_DEFAULT ? a->effort : md ? md->effort : (u8)EFF_DEFAULT;
    *effort = effort_for(a, model, want);
}

bool state_settings_resolve(SessionSettings* st) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, st->account);
    if (!a || (st->model[0] && st->effort != EFF_DEFAULT)) return false;
    char model[96];
    u8 effort;
    state_account_defaults(a, model, sizeof(model), &effort);
    bool changed = false;
    if (!st->model[0] && model[0]) {
        str_copy(st->model, sizeof(st->model), model);
        changed = true;
    }
    if (st->effort == EFF_DEFAULT) {
        const u8 e = effort_for(a, st->model, effort);
        changed |= e != EFF_DEFAULT;
        st->effort = e;
    }
    return changed;
}

bool state_session_defaults(const char* project_id, SessionSettings* out) {
    const bool chat = chats_is(project_id);
    const Project* p = chat ? nullptr : projects_find(&g_projects, project_id);
    if (!chat && !p) return false;
    SessionSettings st = {};
    st.account = p && p->default_account ? p->default_account : g_config.default_account;
    const Account* a = acct_find((const AcctTable*)&g_accounts, st.account);
    if (!a || (a->flags & AF_DISABLED)) {     // no usable default: the first enabled account
        a = nullptr;
        for (u32 i = 0; i < g_accounts.rows.count && !a; ++i)
            if (!(g_accounts.rows.data[i].flags & AF_DISABLED)) a = &g_accounts.rows.data[i];
        st.account = a ? a->id : 0;
    }
    // Project defaults, else the account's own, else Settings → Models (always a concrete model + effort).
    if (p && p->default_model[0]) str_copy(st.model, sizeof(st.model), p->default_model);
    st.effort = p ? p->default_effort : (u8)EFF_DEFAULT;
    state_settings_resolve(&st);
    st.mode = PERM_ASK;
    perm_mode_parse(p && p->default_mode[0] ? p->default_mode : g_config.default_mode, &st.mode);
    *out = st;
    return true;
}

AgentSession* state_create_session(const char* project_id, const SessionSettings* st, bool activate) {
    SessionSettings def;
    if (!st) {
        if (!state_session_defaults(project_id, &def)) return nullptr;
        st = &def;
    } else if (!chats_is(project_id) && !projects_find(&g_projects, project_id)) {
        return nullptr;
    }
    if (g_sessions.count == APP_SESSIONS_MAX) return nullptr;
    if (Project* p = projects_find(&g_projects, project_id)) {
        p->last_used_ms = tr_now_ms();
        state_projects_changed();
    }
    return add_open(sess_create(project_id, st), project_id, activate);
}

const char* state_project_name(const char* project_id) {
    if (chats_is(project_id)) return CHATS_NAME;
    const Project* p = projects_find(&g_projects, project_id);
    return p && p->name[0] ? p->name : project_id;
}

bool state_session_root(const char* project_id, const char* session_id, bool create, char* out, u32 cap) {
    if (cap) out[0] = 0;
    if (chats_is(project_id)) return chats_scratch_dir(session_id, create, out, cap);
    const Project* p = projects_find(&g_projects, project_id);
    return p && p->root_count && str_copy(out, cap, p->roots[0]) == (u32)strlen(p->roots[0]);
}

// Untitled, unpinned, nothing sent, nothing running and (chats) no scratch folder yet: not worth keeping once left.
static bool session_blank(const OpenSession* o) {
    AgentSession* s = o->s;
    sess_lock_read(s);
    const SessionHeader* h = sess_header(s);
    const Transcript* t = sess_transcript(s);
    const SessStatus* st = sess_status(s);
    const bool blank = h && !h->title[0] && !h->flags && t &&!t->msgs.count && !sess_live(s) && (!st || st->state == SS_IDLE || st->state == SS_ERROR);
    sess_unlock_read(s);
    if (!blank || !chats_is(o->project)) return blank;
    char dir[1024];
    return !chats_scratch_dir(o->id, false, dir, sizeof(dir)) || !path_is_dir(dir);
}

// Keeps the active session a tab: when it points at a background session, the next tab to the right, else to the
// left, else none.
static void fix_active() {
    const i32 n = (i32)g_sessions.count;
    i32 a = g_sessions.active < n ? g_sessions.active : n - 1;
    if (a >= 0 && g_sessions.open[a].background) {
        i32 pick = -1;
        for (i32 i = a + 1; i < n && pick < 0; ++i)
            if (!g_sessions.open[i].background) pick = i;
        for (i32 i = a - 1; i >= 0 && pick < 0; --i)
            if (!g_sessions.open[i].background) pick = i;
        a = pick;
    }
    g_sessions.active = a;
}

bool state_close_session(i32 index) {
    if (index < 0 || (u32)index >= g_sessions.count) return false;
    OpenSession o = g_sessions.open[index];
    const bool blank = session_blank(&o);
    sess_close(o.s);
    memmove(&g_sessions.open[index], &g_sessions.open[index + 1], (g_sessions.count - (u32)index - 1) * sizeof(OpenSession));
    --g_sessions.count;
    if (g_sessions.active > index) --g_sessions.active;
    fix_active();
    if (!blank || !session_delete(o.project, o.id)) return false;
    chat_draft_drop(o.project, o.id);
    return true;
}

bool state_close_tab(i32 index, bool keep_tasks) {
    if (index < 0 || (u32)index >= g_sessions.count) return false;
    OpenSession* o = &g_sessions.open[index];
    o->keep_tasks = keep_tasks;
    if (!still_working(o)) {
        state_close_session(index);
        return false;
    }
    o->background = true;
    fix_active();
    return true;
}

static bool move_fail(char* why, u32 cap, const char* reason) {
    str_copy(why, cap, reason);
    return false;
}

bool state_move_session(const char* from_project, const char* session_id, const char* to_project, char* why, u32 cap) {
    if (cap) why[0] = 0;
    if (!strcmp(from_project, to_project)) return move_fail(why, cap, "It is already there.");
    if (!chats_is(to_project) && !projects_find(&g_projects, to_project)) return move_fail(why, cap, "There is no such project.");
    i32 open = -1;
    for (u32 i = 0; i < g_sessions.count && open < 0; ++i)
        if (!strcmp(g_sessions.open[i].project, from_project) && !strcmp(g_sessions.open[i].id, session_id)) open = (i32)i;
    if (open >= 0) {
        if (sess_busy(g_sessions.open[open].s)) return move_fail(why, cap, "It is running: stop it or let its turn end first.");
        sess_close(g_sessions.open[open].s);        // writes a changed header first
    }
    const bool moved = sess_move(from_project, to_project, session_id);
    if (open >= 0) {                                // the same tab, now on the moved (or, failing that, the old) file
        OpenSession* o = &g_sessions.open[open];
        const char* now = moved ? to_project : from_project;
        o->s = sess_open(now, session_id);
        str_copy(o->project, sizeof(o->project), now);
        if (!o->s) {
            memmove(o, o + 1, (g_sessions.count - (u32)open - 1) * sizeof(OpenSession));
            --g_sessions.count;
            if (g_sessions.active > open) --g_sessions.active;
            fix_active();
        }
    }
    if (!moved) return move_fail(why, cap, "Its file couldn't be moved (in use, or a session with that id is already there).");
    chat_draft_move(from_project, session_id, to_project);
    ade_spawn_moved(from_project, session_id, to_project);
    return true;
}

void state_show_tab(i32 index) {
    if (index < 0 || (u32)index >= g_sessions.count) return;
    g_sessions.open[index].background = g_sessions.open[index].keep_tasks = false;
    if (g_sessions.active < 0) g_sessions.active = index;
}

// Switching away from a blank session closes (and so deletes) it: "New chat" clicks don't pile up "Untitled" rows.
static void drop_left_blank() {
    static char s_project[sizeof(OpenSession::project)], s_id[sizeof(OpenSession::id)];
    const OpenSession* a = state_active_session() ? &g_sessions.open[g_sessions.active] : nullptr;
    if (a && !strcmp(a->project, s_project) && !strcmp(a->id, s_id)) return;
    for (u32 i = 0; i < g_sessions.count && s_id[0]; ++i)
        if (!strcmp(g_sessions.open[i].project, s_project) && !strcmp(g_sessions.open[i].id, s_id)) {
            // A draft typed into it keeps it (it comes back in the composer when the session is shown again).
            const OpenSession* o = &g_sessions.open[i];
            if (session_blank(o) && !chat_draft_has(o->project, o->id)) state_close_session((i32)i);
            break;
        }
    a = state_active_session() ? &g_sessions.open[g_sessions.active] : nullptr;
    str_copy(s_project, sizeof(s_project), a ? a->project : "");
    str_copy(s_id, sizeof(s_id), a ? a->id : "");
}

// Bundled programs (rg, fd, jq, python) ship in <exe dir>\bin.
static bool bundled_bin_dir(char* out, u32 cap) {
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (!slash) return false;
    wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - exe), L"bin");
    const DWORD attr = GetFileAttributesW(exe);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    return utf8_from_wide_trunc(out, cap, exe) > 0;
}

bool state_turn_context(const char* project_id, const char* session_id, u32 account, TurnContext* out) {
    static PermRule s_rules[CONFIG_RULE_MAX];
    static const char* s_extra[PROJECT_ROOTS_MAX];
    static char s_bash[1024], s_bin[1024], s_chat_root[1024], s_chat_line[1536];
    static char* s_instructions;
    static Vec<char> s_project_instructions;        // saved instructions + the instructions file's text
    const bool chat = chats_is(project_id);
    Project* p = chat ? nullptr : projects_find(&g_projects, project_id);
    const Account* a = acct_find((const AcctTable*)&g_accounts, account);
    if (!a || (!chat && (!p || !p->root_count))) return false;
    if (chat && !chats_scratch_dir(session_id, true, s_chat_root, sizeof(s_chat_root))) return false;
    memset(out, 0, sizeof(*out));
    out->account = *a;
    if (p) {
        out->root = p->roots[0];
        for (u32 i = 1; i < p->root_count; ++i) s_extra[i - 1] = p->roots[i];
        out->extra_roots = s_extra;
        out->extra_root_count = p->root_count - 1;
    }
    u32 n = 0;
    for (u32 i = 0; i < g_config.rule_count && n < CONFIG_RULE_MAX; ++i) {
        char err[128];
        if (perm_rule_parse(g_config.rules[i], &s_rules[n], err, sizeof(err))) ++n;
    }
    out->rules = s_rules;
    out->rule_count = n;
    free(s_instructions);
    s_instructions = config_instructions_load(nullptr);
    out->global_instructions = s_instructions ? s_instructions : "";
    if (p) {
        prompt_project_instructions(p->instructions, p->roots[0], p->instructions_file, &s_project_instructions);
        out->project_instructions = s_project_instructions.data ? s_project_instructions.data : "";
        out->read_agents_md = g_config.read_agents_md && !(p->flags & PRJ_NO_AGENTS_MD);
        out->read_claude_md = g_config.read_claude_md && !(p->flags & PRJ_NO_CLAUDE_MD);
        out->read_gemini_md = g_config.read_gemini_md && !(p->flags & PRJ_NO_GEMINI_MD);
        out->use_worktrees = g_config.worktrees && !(p->flags & PRJ_NO_WORKTREES);
    } else {
        chats_turn_context(out, s_chat_root, s_chat_line, sizeof(s_chat_line));
    }
    if (g_config.shell[0]) str_copy(s_bash, sizeof(s_bash), g_config.shell);
    else if (!gitbash_find(s_bash, sizeof(s_bash))) s_bash[0] = 0;
    out->bash_path = s_bash[0] ? s_bash : nullptr;
    out->bin_dir = bundled_bin_dir(s_bin, sizeof(s_bin)) ? s_bin : nullptr;
    out->preamble_override = settings_preamble_override();
    out->ai_title = g_config.ai_titles;
    out->watch_ci = g_config.watch_pr_ci;
    out->hide_browser = browser_state() != BROWSER_READY;
    out->hide_peregrine = !peregrine_mcp_active();
    return true;
}
