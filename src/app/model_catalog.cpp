// Minimal catalog: compiled-in rows only. The wave-2 accounts agent adds the background model-list refresh.
#include "app/model_catalog.h"
#include "app/state.h"

u32 catalog_models(u32 account_id, CatalogEntry* out, u32 cap) {
    const Account* a = acct_find((const AcctTable*)&g_accounts, account_id);
    if (!a) return 0;
    const ModelCaps* rows[CATALOG_MAX];
    const u32 n = model_list(a->provider, rows, cap < CATALOG_MAX ? cap : CATALOG_MAX);
    for (u32 i = 0; i < n; ++i) out[i] = CatalogEntry{ rows[i], false };
    return n;
}

void catalog_refresh(u32) {}

u8 catalog_state(u32, char* err, u32 cap) {
    if (err && cap) err[0] = 0;
    return 0;
}
