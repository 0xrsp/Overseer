#pragma once
// Models offered for an account (UI thread): the compiled-in ModelCaps rows of its provider merged with the ids its
// model-list endpoint returned (fetched in the background, cached per account in memory and in models_cache.tsv in
// the data folder). Harness accounts report their models through ACP later.
//
// Refreshes: once per run on the first catalog_models call for an API-key account, and whenever the accounts
// manager adds an account / replaces its key / changes its base URL. Results land at the end of a frame
// (HOOK_FRAME), so CatalogEntry pointers stay valid for the rest of the frame they were returned in.
#include "llm/models.h"

constexpr u32 CATALOG_MAX = 128;

struct CatalogEntry {
    const ModelCaps* caps;      // table row, or a synthesized row owned by the catalog (MF_FROM_API)
    bool listed;                // the provider's list endpoint returned it (false: table only / not fetched yet)
};

// Entries for an account, best first (table order, then API-only ids). Returns the count (≤ cap).
u32 catalog_models(u32 account_id, CatalogEntry* out, u32 cap);
// Starts a background refresh of the account's model list (no-op while one runs); the UI wakes when it lands.
void catalog_refresh(u32 account_id);
// State of the last refresh: 0 = never, 1 = running, 2 = ok, 3 = failed (message in err).
enum CatalogState : u8 { CAT_NEVER, CAT_RUNNING, CAT_OK, CAT_FAILED };
u8 catalog_state(u32 account_id, char* err, u32 cap);
// Ids the last successful refresh returned (after filtering out embedding / audio / image models).
u32 catalog_listed_count(u32 account_id);
// Drops everything cached for a removed account (cancels a running refresh).
void catalog_forget(u32 account_id);
