// What harness agents advertised, per account (agent/harness.h): models, thought levels, modes. In memory behind a
// lock, persisted in harness_models.tsv (data folder; skipped with --ini none) so the composer shows them after a
// restart. Plus the per-harness run status (agent version, last error) for the UI.
//
// harness_models.tsv: one line per row, tab-separated:  <account> <harness> <kind> <id> <name>
//   kind: A (agent: id = name, name = version), M (model), E (effort value), O (mode), cM / cE / cO (current id).
#include "acct/accounts.h"
#include "agent/harness_models.h"
#include "config/file_io.h"
#include "core/json.h"
#include "core/str.h"
#include "project/paths.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 OPT_SLOTS = 32;
constexpr u32 FILE_MAX = 1024 * 1024;

struct ModelsCache {
    SRWLOCK lock;
    bool loaded;
    HarnessOptions* rows[OPT_SLOTS];        // heap, account != 0
    HarnessRunInfo run[HARNESS_COUNT];
};
ModelsCache g_mc = { SRWLOCK_INIT };

void copy_choice(HarnessChoice* c, const char* id, const char* name) {
    str_copy(c->id, sizeof(c->id), id);
    str_copy(c->name, sizeof(c->name), name && *name ? name : id);
}

HarnessOptions* find_locked(u32 account) {
    for (HarnessOptions* o : g_mc.rows)
        if (o && o->account == account) return o;
    return nullptr;
}

// Slot for `account` (the oldest row goes when full).
HarnessOptions* claim_locked(u32 account) {
    if (HarnessOptions* o = find_locked(account)) return o;
    u32 pick = 0;
    for (u32 i = 0; i < OPT_SLOTS; ++i) {
        if (!g_mc.rows[i]) { pick = i; break; }
        if (g_mc.rows[i]->updated_ms < g_mc.rows[pick]->updated_ms) pick = i;
    }
    if (!g_mc.rows[pick]) g_mc.rows[pick] = (HarnessOptions*)calloc(1, sizeof(HarnessOptions));
    HarnessOptions* o = g_mc.rows[pick];
    if (o) {
        memset(o, 0, sizeof(*o));
        o->account = account;
    }
    return o;
}

// Cleans a field for the tab-separated file (tabs / newlines → spaces).
void put_field(Vec<char>* out, const char* s) {
    for (; *s; ++s) {
        const char c = *s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s;
        buf_append(out, &c, 1);
    }
}

void put_row(Vec<char>* out, const HarnessOptions* o, const char* kind, const char* id, const char* name) {
    buf_printf(out, "%u\t%u\t%s\t", o->account, (unsigned)o->harness, kind);
    put_field(out, id);
    buf_append(out, "\t", 1);
    put_field(out, name);
    buf_append(out, "\n", 1);
}

bool file_path(char* out, u32 cap) { return paths_data_file("harness_models.tsv", out, cap); }

void save_locked() {
    if (paths_ini_none()) return;
    char path[PATH_CAP];
    if (!file_path(path, sizeof(path))) return;
    Vec<char> t = {};
    for (const HarnessOptions* o : g_mc.rows) {
        if (!o) continue;
        put_row(&t, o, "A", o->agent_name, o->agent_version);
        for (u32 i = 0; i < o->model_count; ++i) put_row(&t, o, "M", o->models[i].id, o->models[i].name);
        for (u32 i = 0; i < o->effort_count; ++i) put_row(&t, o, "E", o->efforts[i].id, o->efforts[i].name);
        for (u32 i = 0; i < o->mode_count; ++i) put_row(&t, o, "O", o->modes[i].id, o->modes[i].name);
        put_row(&t, o, "cM", o->model, "");
        put_row(&t, o, "cE", o->effort, "");
        put_row(&t, o, "cO", o->mode, "");
    }
    if (t.count) file_write_atomic(path, t.data, t.count);
    else file_delete(path);
    vec_free(&t);
}

// Splits one line into up to 5 tab-separated fields (in place).
u32 split_tabs(char* line, char** f) {
    u32 n = 0;
    f[n++] = line;
    for (char* c = line; *c && n < 5; ++c)
        if (*c == '\t') {
            *c = 0;
            f[n++] = c + 1;
        }
    return n;
}

void load_locked() {
    g_mc.loaded = true;
    char path[PATH_CAP];
    if (paths_ini_none() || !file_path(path, sizeof(path))) return;
    u32 len = 0;
    char* text = file_read_all(path, FILE_MAX, &len);
    if (!text) return;
    for (char* line = text; line && *line;) {
        char* nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char* f[5];
        if (split_tabs(line, f) == 5) {
            const u32 account = (u32)strtoul(f[0], nullptr, 10);
            const u32 h = (u32)strtoul(f[1], nullptr, 10);
            HarnessOptions* o = account && h && h < HARNESS_COUNT ? claim_locked(account) : nullptr;
            if (o) {
                o->harness = (u8)h;
                o->updated_ms = 1;
                const char* k = f[2];
                if (!strcmp(k, "A")) {
                    str_copy(o->agent_name, sizeof(o->agent_name), f[3]);
                    str_copy(o->agent_version, sizeof(o->agent_version), f[4]);
                } else if (!strcmp(k, "M") && o->model_count < HARNESS_MAX_MODELS) {
                    copy_choice(&o->models[o->model_count++], f[3], f[4]);
                } else if (!strcmp(k, "E") && o->effort_count < HARNESS_MAX_CHOICES) {
                    copy_choice(&o->efforts[o->effort_count++], f[3], f[4]);
                    const u8 e = harness_effort_from_value(f[3]);
                    if (e < EFF_COUNT) o->effort_mask |= (u8)(1u << e);
                } else if (!strcmp(k, "O") && o->mode_count < HARNESS_MAX_CHOICES) {
                    copy_choice(&o->modes[o->mode_count++], f[3], f[4]);
                } else if (!strcmp(k, "cM")) {
                    str_copy(o->model, sizeof(o->model), f[3]);
                } else if (!strcmp(k, "cE")) {
                    str_copy(o->effort, sizeof(o->effort), f[3]);
                } else if (!strcmp(k, "cO")) {
                    str_copy(o->mode, sizeof(o->mode), f[3]);
                }
            }
        }
        line = nl ? nl + 1 : nullptr;
    }
    free(text);
}

bool word_eq(const char* a, const char* b) { return a && b && str_ieq(a, b); }

}  // namespace

// ---- effort names ----

u8 harness_effort_from_value(const char* v) {
    if (!v || !*v) return EFF_DEFAULT;
    static const struct { const char* name; u8 e; } MAP[] = {
        { "none", EFF_NONE },       { "off", EFF_NONE },          { "minimal", EFF_MINIMAL }, { "low", EFF_LOW },
        { "medium", EFF_MEDIUM },   { "high", EFF_HIGH },         { "xhigh", EFF_XHIGH },     { "x-high", EFF_XHIGH },
        { "extra", EFF_XHIGH },     { "extra high", EFF_XHIGH },  { "extra_high", EFF_XHIGH }, { "max", EFF_MAX },
        { "maximum", EFF_MAX },
    };
    for (const auto& m : MAP)
        if (word_eq(v, m.name)) return m.e;
    return EFF_DEFAULT;
}

const char* harness_effort_value(const HarnessOptions* o, u8 effort) {
    if (effort >= EFF_COUNT) return nullptr;
    for (u32 i = 0; i < o->effort_count; ++i)
        if (harness_effort_from_value(o->efforts[i].id) == effort || harness_effort_from_value(o->efforts[i].name) == effort)
            return o->efforts[i].id;
    return nullptr;
}

// ---- options from session/new ----

static const AcpConfigOption* option_of(const AcpConfig* c, const char* category) {
    for (u32 i = 0; i < c->count; ++i)
        if (!strcmp(c->options[i].category, category) && !strcmp(c->options[i].type, "select")) return &c->options[i];
    return nullptr;
}

void hmodels_from_session(const AcpAgentInfo* a, const AcpSessionInfo* info, HarnessOptions* o) {
    const u32 account = o->account;
    const u8 harness = o->harness;
    memset(o, 0, sizeof(*o));
    o->account = account;
    o->harness = harness;
    if (a) {
        str_copy(o->agent_name, sizeof(o->agent_name), a->title[0] ? a->title : a->name);
        str_copy(o->agent_version, sizeof(o->agent_version), a->version);
    }
    const AcpConfig* cfg = info->has_config ? &info->config : nullptr;
    const AcpConfigOption* model = cfg ? option_of(cfg, "model") : nullptr;
    if (model) {
        for (u32 i = 0; i < model->value_count && o->model_count < HARNESS_MAX_MODELS; ++i) {
            const AcpSelectValue* v = &cfg->values[model->first_value + i];
            copy_choice(&o->models[o->model_count++], v->value, v->name);
        }
        str_copy(o->model, sizeof(o->model), model->current);
    } else if (info->has_models) {
        for (u32 i = 0; i < info->models.count && o->model_count < HARNESS_MAX_MODELS; ++i)
            copy_choice(&o->models[o->model_count++], info->models.models[i].id, info->models.models[i].name);
        str_copy(o->model, sizeof(o->model), info->models.current);
    }
    const AcpConfigOption* effort = cfg ? option_of(cfg, "thought_level") : nullptr;
    if (effort) {
        for (u32 i = 0; i < effort->value_count && o->effort_count < HARNESS_MAX_CHOICES; ++i) {
            const AcpSelectValue* v = &cfg->values[effort->first_value + i];
            copy_choice(&o->efforts[o->effort_count++], v->value, v->name);
            u8 e = harness_effort_from_value(v->value);
            if (e == EFF_DEFAULT) e = harness_effort_from_value(v->name);
            if (e < EFF_COUNT) o->effort_mask |= (u8)(1u << e);
        }
        str_copy(o->effort, sizeof(o->effort), effort->current);
    }
    const AcpConfigOption* mode = cfg ? option_of(cfg, "mode") : nullptr;
    if (mode) {
        for (u32 i = 0; i < mode->value_count && o->mode_count < HARNESS_MAX_CHOICES; ++i) {
            const AcpSelectValue* v = &cfg->values[mode->first_value + i];
            copy_choice(&o->modes[o->mode_count++], v->value, v->name);
        }
        str_copy(o->mode, sizeof(o->mode), mode->current);
    } else if (info->has_modes) {
        for (u32 i = 0; i < info->modes.count && o->mode_count < HARNESS_MAX_CHOICES; ++i)
            copy_choice(&o->modes[o->mode_count++], info->modes.modes[i].id, info->modes.modes[i].name);
        str_copy(o->mode, sizeof(o->mode), info->modes.current);
    }
}

void hmodels_store(u32 account, u8 harness, const AcpAgentInfo* a, const AcpSessionInfo* info) {
    HarnessOptions* fresh = (HarnessOptions*)calloc(1, sizeof(HarnessOptions));
    if (!fresh) return;
    fresh->account = account;
    fresh->harness = harness;
    hmodels_from_session(a, info, fresh);
    fresh->updated_ms = tr_now_ms();
    AcquireSRWLockExclusive(&g_mc.lock);
    if (!g_mc.loaded) load_locked();
    if (HarnessOptions* o = claim_locked(account)) {
        *o = *fresh;
        save_locked();
    }
    ReleaseSRWLockExclusive(&g_mc.lock);
    free(fresh);
}

void hmodels_reload() {
    AcquireSRWLockExclusive(&g_mc.lock);
    for (HarnessOptions*& o : g_mc.rows) {
        free(o);
        o = nullptr;
    }
    load_locked();
    ReleaseSRWLockExclusive(&g_mc.lock);
}

bool harness_options(u32 account, HarnessOptions* out) {
    memset(out, 0, sizeof(*out));
    AcquireSRWLockExclusive(&g_mc.lock);
    if (!g_mc.loaded) load_locked();
    const HarnessOptions* o = account ? find_locked(account) : nullptr;
    if (o) *out = *o;
    ReleaseSRWLockExclusive(&g_mc.lock);
    return o != nullptr;
}

void harness_options_forget(u32 account) {
    AcquireSRWLockExclusive(&g_mc.lock);
    for (HarnessOptions*& o : g_mc.rows)
        if (o && o->account == account) {
            free(o);
            o = nullptr;
            save_locked();
        }
    ReleaseSRWLockExclusive(&g_mc.lock);
}

// ---- run status ----

void hrun_note_agent(u8 harness, const AcpAgentInfo* a) {
    if (harness >= HARNESS_COUNT) return;
    AcquireSRWLockExclusive(&g_mc.lock);
    HarnessRunInfo* r = &g_mc.run[harness];
    str_copy(r->agent_name, sizeof(r->agent_name), a->title[0] ? a->title : a->name);
    str_copy(r->agent_version, sizeof(r->agent_version), a->version);
    ReleaseSRWLockExclusive(&g_mc.lock);
}

void hrun_note_error(u8 harness, const char* msg) {
    if (harness >= HARNESS_COUNT) return;
    AcquireSRWLockExclusive(&g_mc.lock);
    HarnessRunInfo* r = &g_mc.run[harness];
    str_copy(r->last_error, sizeof(r->last_error), msg ? msg : "");
    r->last_error_ms = msg && *msg ? tr_now_ms() : 0;
    ReleaseSRWLockExclusive(&g_mc.lock);
}

void harness_run_info(u8 harness, HarnessRunInfo* out) {
    memset(out, 0, sizeof(*out));
    if (harness >= HARNESS_COUNT) return;
    AcquireSRWLockShared(&g_mc.lock);
    *out = g_mc.run[harness];
    ReleaseSRWLockShared(&g_mc.lock);
}
