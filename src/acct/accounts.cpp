// Account table, accounts.ini, harness folders (accounts.h).
#include "acct/accounts.h"
#include "config/file_io.h"
#include "config/ini.h"
#include "core/str.h"
#include "llm/transcript.h"
#include "project/paths.h"
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u64 ACCOUNTS_FILE_MAX = 4 * MiB;
constexpr u32 ACCOUNTS_MAX = 4096;
const char* const KIND_IDS[ACCT_KIND_COUNT] = { "api_key", "chatgpt", "harness", "cloud" };
const char* const HARNESS_IDS[HARNESS_COUNT] = { "", "claude", "codex", "agy" };

// "claude,codex,agy" → bit (1 << Harness) each; unknown names are ignored.
u8 parse_harness_set(const char* s) {
    u8 set = 0;
    while (s && *s) {
        const char* e = strchr(s, ',');
        const u32 n = e ? (u32)(e - s) : (u32)strlen(s);
        char name[16];
        if (n < sizeof(name)) {
            memcpy(name, s, n);
            name[n] = 0;
            u32 a = 0, b = n;
            while (a < b && name[a] == ' ') ++a;
            while (b > a && name[b - 1] == ' ') name[--b] = 0;
            if (const u8 h = harness_from_id(name + a)) set |= (u8)(1u << h);
        }
        s = e ? e + 1 : nullptr;
    }
    return set;
}
}  // namespace

const char* acct_kind_id(u8 kind) { return kind < ACCT_KIND_COUNT ? KIND_IDS[kind] : ""; }
const char* harness_id(u8 h) { return h < HARNESS_COUNT ? HARNESS_IDS[h] : ""; }

u8 acct_kind_from_id(const char* id) {
    for (u8 i = 0; i < ACCT_KIND_COUNT; ++i)
        if (str_ieq(id, KIND_IDS[i])) return i;
    return ACCT_KIND_COUNT;
}

u8 harness_from_id(const char* id) {
    for (u8 i = 1; i < HARNESS_COUNT; ++i)
        if (str_ieq(id, HARNESS_IDS[i])) return i;
    return HARNESS_NONE;
}

void acct_free(AcctTable* t) {
    vec_free(&t->rows);
    t->next_id = 0;
    t->auto_added = 0;
}

Account* acct_find(AcctTable* t, u32 id) {
    for (u32 i = 0; id && i < t->rows.count; ++i)
        if (t->rows.data[i].id == id) return &t->rows.data[i];
    return nullptr;
}

const Account* acct_find(const AcctTable* t, u32 id) { return acct_find((AcctTable*)t, id); }

void acct_parse(AcctTable* t, const char* text, u64 len) {
    t->rows.count = 0;
    t->next_id = 1;
    t->auto_added = 0;
    IniDoc d = {};
    if (!ini_parse(&d, text, len)) {
        ini_free(&d);
        return;
    }
    const u32 head = ini_section(&d, "Accounts");
    t->next_id = (u32)ini_get_i64(&d, head, "NextId", 1, 1, 0xFFFFFFFEll);
    t->auto_added = parse_harness_set(ini_get(&d, head, "AutoAdded"));
    u8 vendor_seen = 0;         // at most one AF_VENDOR_LOGIN row per harness (the first wins)
    for (u32 s = ini_section(&d, "Account"); s != INI_NONE && t->rows.count < ACCOUNTS_MAX; s = ini_section(&d, "Account", s)) {
        Account a = {};
        a.id = (u32)ini_get_i64(&d, s, "Id", 0, 0, 0xFFFFFFFEll);
        a.kind = acct_kind_from_id(ini_get(&d, s, "Kind"));
        if (!a.id || a.kind == ACCT_KIND_COUNT || acct_find(t, a.id)) continue;
        a.provider = provider_from_id(ini_get(&d, s, "Provider"));
        a.harness = a.kind == ACCT_HARNESS ? harness_from_id(ini_get(&d, s, "Harness")) : (u8)HARNESS_NONE;
        if (a.kind == ACCT_HARNESS && a.harness == HARNESS_NONE) continue;
        if (a.kind == ACCT_HARNESS) a.provider = PROV_HARNESS;
        a.flags = (u8)ini_get_i64(&d, s, "Flags", 0, 0, 0xFF);
        ini_get_str(&d, s, "Label", a.label, sizeof(a.label));
        ini_get_str(&d, s, "BaseUrl", a.base_url, sizeof(a.base_url));
        ini_get_str(&d, s, "ConfigDir", a.config_dir, sizeof(a.config_dir));
        ini_get_str(&d, s, "Model", a.model, sizeof(a.model));
        a.effort = effort_from_id(ini_get(&d, s, "Effort"));
        a.color = (u32)ini_get_u64(&d, s, "Color", 0);
        a.created_ms = ini_get_u64(&d, s, "Created", 0);
        a.last_used_ms = ini_get_u64(&d, s, "LastUsed", 0);
        if (a.flags & AF_VENDOR_LOGIN) {
            const u8 bit = (u8)(1u << a.harness);
            if (a.kind != ACCT_HARNESS || (vendor_seen & bit)) a.flags &= (u8)~AF_VENDOR_LOGIN;
            else vendor_seen |= bit;
        }
        if (a.flags & AF_VENDOR_LOGIN) a.config_dir[0] = 0;   // the vendor's default folder; never one of ours
        if (vec_push(&t->rows, a) && a.id >= t->next_id) t->next_id = a.id + 1;
    }
    ini_free(&d);
}

void acct_write(const AcctTable* t, Vec<char>* out) {
    ini_put_section(out, "Accounts");
    ini_put_u64(out, "NextId", t->next_id ? t->next_id : 1);
    if (t->auto_added) {
        char set[64] = "";
        for (u8 h = HARNESS_NONE + 1; h < HARNESS_COUNT; ++h) {
            if (!(t->auto_added & (1u << h))) continue;
            if (set[0]) str_append(set, sizeof(set), ",");
            str_append(set, sizeof(set), HARNESS_IDS[h]);
        }
        ini_put(out, "AutoAdded", set);
    }
    for (u32 i = 0; i < t->rows.count; ++i) {
        const Account* a = &t->rows.data[i];
        ini_put_section(out, "Account");
        ini_put_u64(out, "Id", a->id);
        ini_put(out, "Provider", provider_id(a->provider));
        ini_put(out, "Kind", acct_kind_id(a->kind));
        if (a->kind == ACCT_HARNESS) ini_put(out, "Harness", harness_id(a->harness));
        ini_put_u64(out, "Flags", a->flags);
        ini_put(out, "Label", a->label);
        if (a->base_url[0]) ini_put(out, "BaseUrl", a->base_url);
        if (a->config_dir[0]) ini_put(out, "ConfigDir", a->config_dir);
        if (a->model[0]) ini_put(out, "Model", a->model);
        if (a->effort != EFF_DEFAULT) ini_put(out, "Effort", effort_id(a->effort));
        ini_put_u64(out, "Color", a->color);
        ini_put_u64(out, "Created", a->created_ms);
        ini_put_u64(out, "LastUsed", a->last_used_ms);
    }
}

static bool accounts_path(const char* path8, char* out, u32 cap) {
    if (path8 && path8[0]) return str_copy(out, cap, path8) > 0;
    return paths_config_file("accounts.ini", out, cap);
}

bool acct_load(AcctTable* t, const char* path8) {
    acct_parse(t, nullptr, 0);
    char path[PATH_CAP];
    if (!accounts_path(path8, path, sizeof(path))) return false;
    u32 len = 0;
    char* text = file_read_all(path, ACCOUNTS_FILE_MAX, &len);
    if (!text) return false;
    acct_parse(t, text, len);
    free(text);
    return true;
}

bool acct_save(const AcctTable* t, const char* path8) {
    char path[PATH_CAP];
    if (!accounts_path(path8, path, sizeof(path))) return false;
    Vec<char> text = {};
    acct_write(t, &text);
    const bool ok = text.count && file_write_atomic(path, text.data, text.count);
    vec_free(&text);
    return ok;
}

u32 acct_add(AcctTable* t, const Account* proto) {
    if (proto->kind >= ACCT_KIND_COUNT || t->rows.count >= ACCOUNTS_MAX) return 0;
    if (!t->next_id) t->next_id = 1;
    Account a = *proto;
    a.id = t->next_id;
    if (a.id >= 0xFFFFFFFEu) return 0;
    a.created_ms = tr_now_ms();
    a.last_used_ms = 0;
    a.config_dir[0] = 0;
    if (a.kind == ACCT_HARNESS) {
        if (a.harness == HARNESS_NONE || a.harness >= HARNESS_COUNT) return 0;
        a.provider = PROV_HARNESS;
        if (a.harness == HARNESS_AGY) {
            for (u32 i = 0; i < t->rows.count; ++i)
                if (t->rows.data[i].kind == ACCT_HARNESS && t->rows.data[i].harness == HARNESS_AGY) return 0;
        } else if (a.flags & AF_VENDOR_LOGIN) {
            if (acct_vendor_login(t, a.harness)) return 0;     // the default login has one account
        } else if (!paths_harness_dir(a.id, a.config_dir, sizeof(a.config_dir))) {
            return 0;
        }
    } else {
        a.harness = HARNESS_NONE;
        a.flags &= (u8)~AF_VENDOR_LOGIN;
    }
    if (!vec_push(&t->rows, a)) return 0;
    t->next_id = a.id + 1;
    return a.id;
}

bool acct_remove(AcctTable* t, u32 id) {
    Account* a = acct_find(t, id);
    if (!a) return false;
    acct_secret_delete(id);
    const u32 i = (u32)(a - t->rows.data);
    memmove(a, a + 1, (size_t)(t->rows.count - i - 1) * sizeof(Account));
    --t->rows.count;
    return true;
}

u32 acct_by_provider(const AcctTable* t, u8 provider, u32* ids, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < t->rows.count; ++i) {
        if (t->rows.data[i].provider != provider) continue;
        if (n < cap) ids[n] = t->rows.data[i].id;
        ++n;
    }
    return n;
}

void acct_touch(AcctTable* t, u32 id) {
    Account* a = acct_find(t, id);
    if (a) a->last_used_ms = tr_now_ms();
}

Account* acct_vendor_login(AcctTable* t, u8 harness) {
    for (u32 i = 0; i < t->rows.count; ++i) {
        Account* a = &t->rows.data[i];
        if (a->kind == ACCT_HARNESS && a->harness == harness && (a->flags & AF_VENDOR_LOGIN)) return a;
    }
    return nullptr;
}

bool acct_harness_dir_is_ours(const char* dir) {
    char root[PATH_CAP];
    if (!dir || !dir[0] || !path_join(root, sizeof(root), paths_data_dir(), "harness\\")) return false;
    const size_t n = strlen(root);
    if (strlen(dir) <= n || _strnicmp(dir, root, n)) return false;
    const char* leaf = dir + n;
    if (strstr(dir, "..") || strchr(leaf, '\\') || strchr(dir, '/') || strchr(leaf, ':')) return false;
    for (const char* c = leaf; *c; ++c)         // our folders are named by account id
        if (*c < '0' || *c > '9') return false;
    return true;
}

bool acct_owned_harness_dir(const Account* a, char* out, u32 cap) {
    if (cap) out[0] = 0;
    if (!a || a->kind != ACCT_HARNESS || (a->flags & AF_VENDOR_LOGIN) || a->harness == HARNESS_AGY) return false;
    if (!acct_harness_dir_is_ours(a->config_dir)) return false;
    return str_copy(out, cap, a->config_dir) == strlen(a->config_dir);
}

bool acct_harness_env(const Account* a, char* name, u32 name_cap, char* value, u32 value_cap) {
    if (name_cap) name[0] = 0;
    if (value_cap) value[0] = 0;
    if (!a || a->kind != ACCT_HARNESS || (a->flags & AF_VENDOR_LOGIN) || !a->config_dir[0]) return false;
    const char* var = a->harness == HARNESS_CLAUDE ? "CLAUDE_CONFIG_DIR" : a->harness == HARNESS_CODEX ? "CODEX_HOME" : nullptr;
    if (!var || strlen(var) >= name_cap || strlen(a->config_dir) >= value_cap) return false;
    str_copy(name, name_cap, var);
    str_copy(value, value_cap, a->config_dir);
    return true;
}
