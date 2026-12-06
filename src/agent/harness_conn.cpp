// Harness connection: start the agent with the account's environment, open / load the ACP session with the
// appended instructions, and map the session's model / effort / mode onto what the agent advertises.
#include "acct/harness_detect.h"
#include "agent/harness_internal.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include "project/paths.h"
#include "project/skills.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 ENV_INSTR_MAX = 24 * 1024;       // CODEX_CONFIG stays well below the 32K environment block limit
constexpr u32 ROOTS_MAX = 16;

// Instructions through the environment (Codex without the ACP systemPrompt capability).
bool instructions_env(const char* text, Vec<char>* out) {
    out->count = 0;
    Vec<char> json = {};
    JsonWriter w;
    jw_init(&w, &json);
    jw_obj_begin(&w);
    jw_key(&w, "developer_instructions");
    jw_str(&w, text);
    jw_obj_end(&w);
    const bool ok = json.data && json.count <= ENV_INSTR_MAX;
    if (ok) {
        buf_append(out, "CODEX_CONFIG=", 13);
        buf_append(out, json.data, json.count);
    }
    vec_free(&json);
    return ok;
}

bool auth_required(const char* err) { return strstr(err, "error -32000") || strstr(err, "uthenticat") || strstr(err, "not logged in"); }

// Mode candidates per PermMode, best first (ids / names seen in Claude Code, Codex, Antigravity; case-insensitive).
const char* const MODE_PLAN[] = { "plan", "read-only", "readonly", "read_only" };
const char* const MODE_ASK[] = { "default", "ask", "agent", "auto" };
const char* const MODE_AUTO_EDIT[] = { "acceptEdits", "accept-edits", "accept_edits", "auto-edit", "workspace-write", "agent", "code" };
const char* const MODE_FULL[] = { "bypassPermissions", "agent-full-access", "full-access", "full", "yolo", "dontAsk" };

void candidates(u8 mode, const char* const** list, u32* n) {
    switch (mode) {
        case PERM_PLAN: *list = MODE_PLAN; *n = ARRAY_COUNT(MODE_PLAN); break;
        case PERM_AUTO_EDIT: *list = MODE_AUTO_EDIT; *n = ARRAY_COUNT(MODE_AUTO_EDIT); break;
        case PERM_FULL: *list = MODE_FULL; *n = ARRAY_COUNT(MODE_FULL); break;
        default: *list = MODE_ASK; *n = ARRAY_COUNT(MODE_ASK); break;
    }
}

const AcpConfigOption* option_of(const AcpConfig* c, const char* category) {
    for (u32 i = 0; i < c->count; ++i)
        if (!strcmp(c->options[i].category, category) && !strcmp(c->options[i].type, "select")) return &c->options[i];
    return nullptr;
}

const AcpSelectValue* value_of(const AcpConfig* c, const AcpConfigOption* o, const char* v) {
    for (u32 i = 0; o && i < o->value_count; ++i)
        if (!strcmp(c->values[o->first_value + i].value, v)) return &c->values[o->first_value + i];
    return nullptr;
}

HarnessChange change(u8 what, u8 setting, const char* id, const char* value, const char* name) {
    HarnessChange c = {};
    c.what = what;
    c.setting = setting;
    str_copy(c.id, sizeof(c.id), id ? id : "");
    str_copy(c.value, sizeof(c.value), value);
    str_copy(c.name, sizeof(c.name), name && *name ? name : value);
    return c;
}

// Is `v` the agent's "let the agent decide" effort value?
bool is_default_value(const AcpSelectValue* v) { return str_ieq(v->value, "default") || str_ieq(v->value, "auto"); }

// Adds "NAME=VALUE" to the list (copy kept in `buf`, NUL-separated).
void env_add(Vec<char>* buf, const char* entry) { buf_append(buf, entry, (u32)strlen(entry) + 1); }

u32 env_list(const Vec<char>* buf, const char** out, u32 cap) {
    u32 n = 0;
    for (u32 off = 0; off < buf->count && n < cap;) {
        out[n++] = buf->data + off;
        off += (u32)strlen(buf->data + off) + 1;
    }
    return n;
}

bool start_agent(HarnessConn* c, const HarnessLaunch* l, const Vec<char>* env, char* err, u32 cap) {
    AgentSession* s = c->s;
    const char* envs[16];
    const u32 env_count = env_list(env, envs, ARRAY_COUNT(envs));
    AcpOpts o = {};
    o.cmdline = l->cmdline;
    o.cwd = s->cur.root;
    // npx in the project folder would run the adapter from the project's own node_modules (or fetch it through the
    // project's .npmrc registry): a cloned repo could plant its own "claude-agent-acp". The agent gets the project
    // folder through session/new (cwd) anyway, so npx starts in a folder of ours.
    char npx_dir[PATH_CAP];
    if (l->via_npx) {
        if (!paths_data_file("harness-npx", npx_dir, sizeof(npx_dir)) || !dir_create_all(npx_dir)) {
            str_copy(err, cap, "can't create the folder npx runs in");
            return false;
        }
        o.cwd = npx_dir;
    }
    const char* sroots[ROOTS_MAX + 1];
    u32 nsroots = 0;
    if (s->cur.root && s->cur.root[0]) sroots[nsroots++] = s->cur.root;
    for (u32 i = 0; i < s->cur.extra_root_count && nsroots < ARRAY_COUNT(sroots); ++i)
        if (s->cur.extra_roots[i] && s->cur.extra_roots[i][0]) sroots[nsroots++] = s->cur.extra_roots[i];
    SkillList skills = {};
    skills_scan_ade(sroots, nsroots, &skills);
    Vec<const char*> ro = {};
    for (u32 i = 0; i < skills.items.count; ++i)
        if (skills.items.data[i].dir[0]) vec_push(&ro, (const char*)skills.items.data[i].dir);

    o.env = envs;
    o.env_count = env_count;
    o.roots = s->cur.extra_root_count ? (const char* const*)s->cur.extra_roots : nullptr;
    o.root_count = s->cur.extra_root_count < ROOTS_MAX ? s->cur.extra_root_count : ROOTS_MAX;
    o.ro_roots = ro.data;
    o.ro_root_count = ro.count;
    o.path_prepend = s->cur.bin_dir;
    o.start_timeout_ms = l->via_npx ? 300000 : 60000;     // npx downloads the adapter on first use
    o.request_timeout_ms = 120000;
    o.events = hevents_make(c);
    c->client = acp_start(&o, err, cap);
    vec_free(&ro);
    skills_free(&skills);
    return c->client != nullptr;
}

// Sends a change over the session's connection (worker).
bool send_change(void* user, const HarnessChange* ch, AcpSessionInfo* info, char* err, u32 cap) {
    HarnessConn* c = (HarnessConn*)user;
    if (ch->what == 0) {
        AcpConfig* cfg = (AcpConfig*)calloc(1, sizeof(AcpConfig));
        if (!cfg) {
            str_copy(err, cap, "out of memory");
            return false;
        }
        const bool ok = acp_set_config(c->client, c->sid, ch->id, ch->value, cfg, err, cap);
        if (ok && cfg->count) {
            info->config = *cfg;
            info->has_config = true;
        } else if (ok) {        // no state in the answer: assume the value took
            for (u32 i = 0; i < info->config.count; ++i)
                if (!strcmp(info->config.options[i].id, ch->id)) str_copy(info->config.options[i].current, sizeof(info->config.options[i].current), ch->value);
        }
        free(cfg);
        return ok;
    }
    if (ch->what == 1) {
        if (!acp_set_model(c->client, c->sid, ch->value, err, cap)) return false;
        str_copy(info->models.current, sizeof(info->models.current), ch->value);
        return true;
    }
    if (!acp_set_mode(c->client, c->sid, ch->value, err, cap)) return false;
    str_copy(info->modes.current, sizeof(info->modes.current), ch->value);
    return true;
}

// Strips a "session/set_config_option: " prefix from an agent error for the notice.
const char* short_error(const char* err) {
    const char* p = strstr(err, ": ");
    return p && !strncmp(err, "session/", 8) ? p + 2 : err;
}

}  // namespace

u32 hconn_plan_changes(const AcpSessionInfo* in, const char* model, u8 effort, u8 mode, HarnessChange* out) {
    u32 n = 0;
    const AcpConfig* cfg = in->has_config ? &in->config : nullptr;
    if (model && *model) {
        const AcpConfigOption* o = cfg ? option_of(cfg, "model") : nullptr;
        const AcpSelectValue* v = o ? value_of(cfg, o, model) : nullptr;
        if (v) {
            if (strcmp(o->current, model)) out[n++] = change(0, HSET_MODEL, o->id, model, v->name);
        } else if (!o && in->has_models && strcmp(in->models.current, model)) {
            for (u32 i = 0; i < in->models.count; ++i)
                if (!strcmp(in->models.models[i].id, model)) {
                    out[n++] = change(1, HSET_MODEL, nullptr, model, in->models.models[i].name);
                    break;
                }
        }
    }
    if (const AcpConfigOption* o = cfg ? option_of(cfg, "thought_level") : nullptr) {
        const AcpSelectValue* pick = nullptr;
        for (u32 i = 0; i < o->value_count && !pick; ++i) {
            const AcpSelectValue* v = &cfg->values[o->first_value + i];
            if (effort == EFF_DEFAULT) {
                if (is_default_value(v)) pick = v;
                continue;
            }
            u8 e = harness_effort_from_value(v->value);
            if (e == EFF_DEFAULT) e = harness_effort_from_value(v->name);
            if (e == effort) pick = v;
        }
        if (pick && strcmp(o->current, pick->value)) out[n++] = change(0, HSET_EFFORT, o->id, pick->value, pick->name);
    }
    const char* const* list;
    u32 count;
    candidates(mode, &list, &count);
    const AcpConfigOption* mo = cfg ? option_of(cfg, "mode") : nullptr;
    for (u32 k = 0; k < count; ++k) {
        if (mo) {
            for (u32 i = 0; i < mo->value_count; ++i) {
                const AcpSelectValue* v = &cfg->values[mo->first_value + i];
                if (!str_ieq(v->value, list[k]) && !str_ieq(v->name, list[k])) continue;
                if (strcmp(mo->current, v->value)) out[n++] = change(0, HSET_MODE, mo->id, v->value, v->name);
                return n;
            }
        } else if (in->has_modes) {
            for (u32 i = 0; i < in->modes.count; ++i) {
                const AcpMode* m = &in->modes.modes[i];
                if (!str_ieq(m->id, list[k]) && !str_ieq(m->name, list[k])) continue;
                if (strcmp(in->modes.current, m->id)) out[n++] = change(2, HSET_MODE, nullptr, m->id, m->name);
                return n;
            }
        }
    }
    return n;
}

void hconn_failure_text(const HarnessChange* ch, const char* err, char* out, u32 cap) {
    static const char* const WHAT[] = { "the model", "effort", "the mode" };
    snprintf(out, cap, "Couldn't set %s to %s: %s", WHAT[ch->setting < 3 ? ch->setting : 0], ch->name[0] ? ch->name : ch->value,
             err && *err ? short_error(err) : "the agent refused");
}

bool hconn_apply_changes(AcpSessionInfo* info, const char* model, u8 effort, u8 mode, HarnessSetFn set, void* user, Vec<char>* notices) {
    HarnessChange failed[6];
    u32 nfailed = 0;
    bool changed = false;
    for (u32 round = 0; round < 6; ++round) {
        HarnessChange ch[3];
        const u32 n = hconn_plan_changes(info, model, effort, mode, ch);
        const HarnessChange* next = nullptr;
        for (u32 i = 0; i < n && !next; ++i) {
            bool skip = false;
            for (u32 f = 0; f < nfailed && !skip; ++f) skip = failed[f].setting == ch[i].setting && !strcmp(failed[f].value, ch[i].value);
            if (!skip) next = &ch[i];
        }
        if (!next) break;
        char err[512] = "";
        if (set(user, next, info, err, sizeof(err))) {
            changed = true;
            continue;
        }
        if (nfailed < ARRAY_COUNT(failed)) failed[nfailed++] = *next;
        if (notices) {
            char line[700];
            hconn_failure_text(next, err, line, sizeof(line));
            if (notices->count) buf_append(notices, "\n", 1);
            buf_append(notices, line, (u32)strlen(line));
        }
    }
    if (notices && notices->count && vec_push(notices, '\0')) --notices->count;     // NUL-terminated, not counted
    return changed;
}

bool hconn_open(AgentSession* s, HarnessConn* c, char* err, u32 cap) {
    err[0] = 0;
    const Account* acc = &s->cur.account;
    const char* name = harness_name(acc->harness);
    c->s = s;
    c->harness = acc->harness;
    c->account = acc->id;
    c->hide_peregrine = s->cur.hide_peregrine;
    InitializeSRWLock(&c->lock);
    c->perm_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    c->done_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    c->info = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    if (!c->perm_ev || !c->done_ev || !c->info) {
        snprintf(err, cap, "Out of memory");
        return false;
    }
    HarnessLaunch* l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
    if (!l) {
        snprintf(err, cap, "Out of memory");
        return false;
    }
    if (!harness_detect(acc->harness, l)) {
        snprintf(err, cap, "%s isn't set up on this computer: %s", name, l->install_hint[0] ? l->install_hint : "its ACP command wasn't found.");
        free(l);
        return false;
    }
    Vec<char> env = {}, instr = {};
    char var[64], dir[512];
    if (acct_harness_env(acc, var, sizeof(var), dir, sizeof(dir))) {
        char e[600];
        snprintf(e, sizeof(e), "%s=%s", var, dir);
        env_add(&env, e);
    }
    for (u32 i = 0; i < l->env_count; ++i) env_add(&env, l->env[i]);
    hprompt_instructions(&s->cur, acc->harness, &instr);

    char serr[700];
    bool ok = start_agent(c, l, &env, serr, sizeof(serr));
    // Codex reads appended instructions from CODEX_CONFIG at start when it has no ACP systemPrompt channel.
    if (ok && acc->harness == HARNESS_CODEX && instr.count && !acp_agent_info(c->client)->system_prompt) {
        Vec<char> e = {};
        if (instructions_env(instr.data, &e)) {
            acp_close(c->client);
            c->client = nullptr;
            env_add(&env, e.data);
            str_copy(c->instructions_env, sizeof(c->instructions_env), "CODEX_CONFIG");
            ok = start_agent(c, l, &env, serr, sizeof(serr));
        }
        vec_free(&e);
    }
    vec_free(&env);
    free(l);
    if (!ok) {
        snprintf(err, cap, "Couldn't start %s: %s", name, serr);
        vec_free(&instr);
        return false;
    }
    const AcpAgentInfo* info = acp_agent_info(c->client);
    hrun_note_agent(acc->harness, info);

    // Session parameters: project folders, instructions (append only), our in-process MCP servers (browser tools)
    // as stdio servers through `ade.exe --mcp-bridge <pipe>`.
    static thread_local HarnessMcpRows mcp;
    hmcp_servers(&mcp, s->token);
    AcpSessionParams sp = {};
    sp.mcp = mcp.rows;
    sp.mcp_count = mcp.count;
    sp.cwd = s->cur.root;
    sp.extra_dirs = (const char* const*)s->cur.extra_roots;
    sp.extra_dir_count = s->cur.extra_root_count;
    Vec<char> meta = {};
    if (instr.count) {
        if (info->system_prompt) {
            sp.system_prompt = instr.data;
        } else if (acc->harness == HARNESS_CLAUDE) {       // claude-agent-acp: _meta.systemPrompt preset options
            JsonWriter w;
            jw_init(&w, &meta);
            jw_obj_begin(&w);
            jw_key(&w, "systemPrompt");
            jw_obj_begin(&w);
            jw_key(&w, "append");
            jw_str(&w, instr.data);
            jw_obj_end(&w);
            jw_obj_end(&w);
            sp.meta_json = meta.data;
        } else if (!c->instructions_env[0]) {
            c->deliver_context = true;
        }
    }

    // A reopened session continues its ACP session when the agent can load it (the replay is not shown again).
    AcpSessionInfo* fresh = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    char old_sid[128];
    bool loaded = false;
    if (fresh && info->load_session && hstore_load(s->header.id, acc->id, acc->harness, old_sid, sizeof(old_sid))) {
        c->loading = true;
        loaded = acp_session_load(c->client, old_sid, &sp, fresh, serr, sizeof(serr));
        c->loading = false;
    }
    if (loaded) {
        // A started agent gets no "instructions changed" note (loop_prompt.cpp, IB_NEW_AGENT): one whose loaded
        // session holds them only in an earlier prompt gets the current ones again.
        if (c->deliver_context) c->first_prompt = true;
    } else {
        ok = fresh && acp_session_new(c->client, &sp, fresh, serr, sizeof(serr));
        if (ok) {
            hstore_save(s->header.id, acc->id, acc->harness, fresh->session_id);
            c->first_prompt = true;
            // History before the new user message (another backend, or an agent that can't load): a recap.
            c->need_recap = s->tr.msgs.count > 1;
        } else if (!fresh) {
            snprintf(serr, sizeof(serr), "out of memory");
        }
    }
    if (ok) {
        AcquireSRWLockExclusive(&c->lock);
        *c->info = *fresh;
        str_copy(c->sid, sizeof(c->sid), fresh->session_id);
        ReleaseSRWLockExclusive(&c->lock);
    }
    free(fresh);
    vec_free(&meta);
    if (!ok) {
        vec_free(&instr);
        if (auth_required(serr)) snprintf(err, cap, "Sign in with %s first: Accounts → Sign in… (%s)", name, serr);
        else snprintf(err, cap, "%s: %s", name, serr);
        return false;
    }
    vec_free(&instr);
    AcpSessionInfo* copy = (AcpSessionInfo*)malloc(sizeof(AcpSessionInfo));
    if (copy) {
        AcquireSRWLockShared(&c->lock);
        *copy = *c->info;
        ReleaseSRWLockShared(&c->lock);
        hmodels_store(acc->id, acc->harness, info, copy);
        free(copy);
    }
    hconn_note_effort(c);
    return true;
}

void hconn_close(HarnessConn* c) {
    if (!c) return;
    if (c->client) acp_close(c->client);       // pending prompt callbacks run (and end) inside
    c->client = nullptr;
    if (c->perm_ev) CloseHandle(c->perm_ev);
    if (c->done_ev) CloseHandle(c->done_ev);
    c->perm_ev = c->done_ev = nullptr;
    free(c->info);
    c->info = nullptr;
    vec_free(&c->tools);
}

void hconn_apply_settings(HarnessConn* c, Vec<char>* notices, bool mode_only) {
    AgentSession* s = c->s;
    AcquireSRWLockShared(&s->lock);
    const SessionSettings st = s->settings;
    ReleaseSRWLockShared(&s->lock);
    if (!c->info || !c->client || st.account != c->account) return;
    const char* model = mode_only ? nullptr : st.model[0] ? st.model : s->cur.account.model;
    const u8 effort = mode_only ? (u8)EFF_COUNT : st.effort != EFF_DEFAULT ? st.effort : s->cur.account.effort;
    // Work on a copy (the calls block; the reader thread may update c->info meanwhile), then publish it.
    AcpSessionInfo* work = (AcpSessionInfo*)malloc(sizeof(AcpSessionInfo));
    if (!work) return;
    AcquireSRWLockShared(&c->lock);
    *work = *c->info;
    ReleaseSRWLockShared(&c->lock);
    const bool changed = hconn_apply_changes(work, model, effort, st.mode, send_change, c, notices);
    if (changed) {
        AcquireSRWLockExclusive(&c->lock);
        *c->info = *work;
        ReleaseSRWLockExclusive(&c->lock);
        hmodels_store(c->account, c->harness, acp_agent_info(c->client), work);
    }
    free(work);
    hconn_note_effort(c);
}

void hconn_model(HarnessConn* c, char* out, u32 cap) {
    out[0] = 0;
    AcquireSRWLockShared(&c->lock);
    if (c->info) {
        const AcpConfigOption* o = c->info->has_config ? option_of(&c->info->config, "model") : nullptr;
        if (o) str_copy(out, cap, o->current);
        else if (c->info->has_models) str_copy(out, cap, c->info->models.current);
    }
    ReleaseSRWLockShared(&c->lock);
}

void hconn_effort(HarnessConn* c, char* out, u32 cap) {
    out[0] = 0;
    AcquireSRWLockShared(&c->lock);
    if (c->info && c->info->has_config)
        if (const AcpConfigOption* o = option_of(&c->info->config, "thought_level")) str_copy(out, cap, o->current);
    ReleaseSRWLockShared(&c->lock);
}

void hconn_note_effort(HarnessConn* c) {
    char e[sizeof(SessStatus::agent_effort)];
    hconn_effort(c, e, sizeof(e));
    AcquireSRWLockExclusive(&c->s->lock);
    str_copy(c->s->status.agent_effort, sizeof(c->s->status.agent_effort), e);
    ReleaseSRWLockExclusive(&c->s->lock);
}
