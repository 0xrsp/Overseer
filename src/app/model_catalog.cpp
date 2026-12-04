// Model catalog per account (app/model_catalog.h): background refreshes, in-memory + file cache, merge with the
// compiled-in capability rows (model_catalog_merge.cpp). Sign in with ChatGPT accounts show exactly the plan's list
// (in the server's order, caps from the table when known) once fetched.
#include "app/model_catalog.h"
#include "app/harness_ui.h"
#include "acct/chatgpt.h"
#include "app/model_catalog_fetch.h"
#include "app/model_catalog_merge.h"
#include "app/panel.h"
#include "app/state.h"
#include "config/file_io.h"
#include "core/str.h"
#include "project/paths.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

namespace {
constexpr u32 CATALOG_SLOTS = 32;
constexpr u32 CACHE_FILE_MAX = 4u * 1024 * 1024;
constexpr u32 CACHE_ROWS_MAX = 16384;

struct CatalogSlot {
    u32 account;                // 0 = free
    u8 state;                   // CatalogState
    bool tried;                 // a refresh was started this run
    bool fetched;               // `api` holds a list (from this run or the cache file)
    bool dirty;                 // entries need a rebuild
    char err[256];
    Vec<ModelInfo> api;         // filtered later by the merge
    ModelFetch* job;
    u32 entry_count;
    CatalogEntry entries[CATALOG_MAX];
    ModelCaps scratch[CATALOG_MAX];
};
}  // namespace

ModelFetch* model_fetch_start_chatgpt(u32 account_id, char* err, u32 cap);     // model_catalog_fetch.cpp

static bool has_catalog(const Account* a) { return a && (a->kind == ACCT_API_KEY || a->kind == ACCT_CHATGPT); }

static CatalogSlot s_slots[CATALOG_SLOTS];
static bool s_cache_loaded;

static CatalogSlot* slot_find(u32 account) {
    for (CatalogSlot& s : s_slots)
        if (account && s.account == account) return &s;
    return nullptr;
}

static void slot_clear(CatalogSlot* s) {
    model_fetch_release(s->job);
    vec_free(&s->api);
    memset(s, 0, sizeof(*s));
}

// Finds or claims a slot; when all are taken, the one of an account that no longer exists, else the last one.
static CatalogSlot* slot_get(u32 account) {
    if (CatalogSlot* s = slot_find(account)) return s;
    CatalogSlot* pick = nullptr;
    for (CatalogSlot& s : s_slots)
        if (!s.account || !acct_find((const AcctTable*)&g_accounts, s.account)) {
            pick = &s;
            break;
        }
    if (!pick) pick = &s_slots[CATALOG_SLOTS - 1];
    slot_clear(pick);
    pick->account = account;
    pick->dirty = true;
    return pick;
}

// ---- cache file ------------------------------------------------------------------------------------------

static bool cache_path(char* out, u32 cap) { return paths_data_file("models_cache.tsv", out, cap); }

static void cache_load() {
    s_cache_loaded = true;
    char path[PATH_CAP];
    if (!cache_path(path, sizeof(path))) return;
    u32 len = 0;
    char* text = file_read_all(path, CACHE_FILE_MAX, &len);
    if (!text) return;
    Vec<CatalogCacheRow> rows = {};
    catalog_cache_parse(text, len, &rows, CACHE_ROWS_MAX);
    free(text);
    for (u32 i = 0; i < rows.count; ++i) {
        const u32 id = rows.data[i].account;
        const Account* a = acct_find((const AcctTable*)&g_accounts, id);
        if (!has_catalog(a)) continue;
        CatalogSlot* s = slot_find(id);
        if (!s) {
            s = slot_get(id);
            s->fetched = true;
        }
        vec_push(&s->api, rows.data[i].m);
        s->dirty = true;
    }
    vec_free(&rows);
}

// Scratch runs (--ini none) don't write it, like every other settings file.
static void cache_save() {
    if (paths_ini_none()) return;
    char path[PATH_CAP];
    if (!cache_path(path, sizeof(path))) return;
    Vec<char> text = {};
    for (const CatalogSlot& s : s_slots)
        if (s.account && s.fetched && acct_find((const AcctTable*)&g_accounts, s.account))
            catalog_cache_write(s.account, s.api.data, s.api.count, &text);
    if (text.count) file_write_atomic(path, text.data, text.count);
    else file_delete(path);
    vec_free(&text);
}

// ---- refresh ---------------------------------------------------------------------------------------------

// Lands finished refreshes (end of frame only: entry pointers handed out during the frame stay valid).
APP_HOOK(catalog_poll, HOOK_FRAME) {
    bool landed = false;
    for (CatalogSlot& s : s_slots) {
        if (!s.job || model_fetch_state(s.job) == FETCH_RUNNING) continue;
        if (model_fetch_state(s.job) == FETCH_OK) {
            const Vec<ModelInfo>* m = model_fetch_models(s.job);
            s.api.count = 0;
            vec_append(&s.api, m->data, m->count);
            s.fetched = true;
            s.state = CAT_OK;
            s.err[0] = 0;
            landed = true;
        } else {
            s.state = CAT_FAILED;
            str_copy(s.err, sizeof(s.err), model_fetch_error(s.job));
        }
        s.dirty = true;
        model_fetch_release(s.job);
        s.job = nullptr;
    }
    if (landed) cache_save();
}

APP_HOOK(catalog_shutdown, HOOK_SHUTDOWN) {
    for (CatalogSlot& s : s_slots) slot_clear(&s);
}

void catalog_refresh(u32 account_id) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, account_id);
    if (!has_catalog(a)) return;
    CatalogSlot* s = slot_get(account_id);
    if (s->job) return;
    s->tried = true;
    if (a->kind == ACCT_CHATGPT) {
        ChatGptStatus st;
        if (!chatgpt_status(account_id, &st) || !st.signed_in || !st.plan) {
            s->state = CAT_FAILED;
            str_copy(s->err, sizeof(s->err), st.signed_in ? "ChatGPT plan usage isn't enabled." : "Not signed in to ChatGPT.");
            return;
        }
        s->job = model_fetch_start_chatgpt(account_id, s->err, sizeof(s->err));
        s->state = s->job ? CAT_RUNNING : CAT_FAILED;
        return;
    }
    char key[2048];
    u32 len = 0;
    const bool has_key = acct_secret_get(account_id, key, sizeof(key), &len);
    if (!has_key) key[0] = 0;
    if (!has_key && a->provider != PROV_COMPAT) {
        s->state = CAT_FAILED;
        str_copy(s->err, sizeof(s->err), "No API key set.");
    } else {
        s->job = model_fetch_start(a->provider, a->base_url, key, s->err, sizeof(s->err));
        s->state = s->job ? CAT_RUNNING : CAT_FAILED;
    }
    SecureZeroMemory(key, sizeof(key));
}

void catalog_forget(u32 account_id) {
    if (CatalogSlot* s = slot_find(account_id)) {
        slot_clear(s);
        cache_save();
    }
}

// ---- queries ---------------------------------------------------------------------------------------------

// ChatGPT plan: the fetched list as is (the plan decides what is available); table caps when the id is known.
static void rebuild_plan(CatalogSlot* s) {
    u32 n = 0;
    for (u32 i = 0; i < s->api.count && n < CATALOG_MAX; ++i) {
        const ModelInfo* m = &s->api.data[i];
        bool dup = false;
        for (u32 j = 0; j < n && !dup; ++j) dup = !strcmp(s->entries[j].caps->id, m->id);
        if (dup || !m->id[0]) continue;
        const ModelCaps* caps = model_find(PROV_OPENAI, m->id);
        if (!caps || strcmp(caps->id, m->id) != 0) {        // unknown, or a variant of a known row: keep its own id / name
            s->scratch[n] = *model_caps(PROV_OPENAI, m->id, &s->scratch[n]);
            s->scratch[n].id = m->id;
            s->scratch[n].name = m->name[0] ? m->name : m->id;
            if (m->context) s->scratch[n].context = m->context;
            caps = &s->scratch[n];
        }
        s->entries[n].caps = caps;
        s->entries[n].listed = true;
        ++n;
    }
    s->entry_count = n;
    s->dirty = false;
}

static void rebuild(CatalogSlot* s, u8 provider, u8 kind) {
    if (kind == ACCT_CHATGPT && s->fetched) {
        rebuild_plan(s);
        return;
    }
    const ModelCaps* rows[CATALOG_MAX];
    CatalogMergeIn in = {};
    in.provider = provider;
    in.table = rows;
    in.table_count = model_list(provider, rows, CATALOG_MAX);
    in.api = s->api.data;
    in.api_count = s->api.count;
    in.fetched = s->fetched;
    s->entry_count = catalog_merge(&in, s->scratch, s->entries, CATALOG_MAX);
    s->dirty = false;
}

u32 catalog_models(u32 account_id, CatalogEntry* out, u32 cap) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, account_id);
    if (!a) return 0;
    if (a->kind == ACCT_HARNESS) return catalog_harness_models(account_id, out, cap);   // what the agent advertised
    if (!s_cache_loaded) cache_load();
    CatalogSlot* s = slot_get(account_id);
    if (!s->tried && has_catalog(a)) catalog_refresh(account_id);
    if (s->dirty) rebuild(s, a->provider, a->kind);
    const u32 n = s->entry_count < cap ? s->entry_count : cap;
    memcpy(out, s->entries, n * sizeof(CatalogEntry));
    return n;
}

u8 catalog_state(u32 account_id, char* err, u32 cap) {
    const CatalogSlot* s = slot_find(account_id);
    if (err && cap) str_copy(err, cap, s && s->state == CAT_FAILED ? s->err : "");
    return s ? s->state : (u8)CAT_NEVER;
}

u32 catalog_listed_count(u32 account_id) {
    CatalogSlot* s = slot_find(account_id);
    if (!s || !s->fetched) return 0;
    const Account* a = acct_find((const AcctTable*)&g_accounts, account_id);
    if (!a) return 0;
    if (s->dirty) rebuild(s, a->provider, a->kind);
    u32 n = 0;
    for (u32 i = 0; i < s->entry_count; ++i) n += s->entries[i].listed;
    return n;
}
