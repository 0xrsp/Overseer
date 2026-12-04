#pragma once
// Pure part of the model catalog (app/model_catalog.h): filtering a provider's model list, merging it with the
// compiled-in ModelCaps rows, and the cache file format. No Win32 / ImGui: tests/test_catalog.cpp compiles the .cpp
// in (the test runner doesn't link src/app).
#include "app/model_catalog.h"
#include "core/vec.h"
#include "llm/provider.h"

// False for ids that aren't chat / agent models (embeddings, speech, image / video generation, moderation, ...).
bool catalog_id_wanted(u8 provider, const char* id);

struct CatalogMergeIn {
    u8 provider;
    const ModelCaps* const* table;  // model_list order (deprecated rows last)
    u32 table_count;
    const ModelInfo* api;           // the list endpoint's rows (may be null)
    u32 api_count;
    bool fetched;                   // api is a real list (else: table rows only, none marked listed)
};

// Table rows first (non-deprecated; a row is `listed` when an API id is it or a dated snapshot of it), then API-only
// ids with conservative caps synthesized into `scratch` (cap rows; ids / names point into in->api, which must
// outlive the result), then deprecated rows (only when listed, or when nothing was fetched). Unwanted ids,
// duplicates and dated snapshots of another listed id are skipped. Returns the count (≤ cap).
u32 catalog_merge(const CatalogMergeIn* in, ModelCaps* scratch, CatalogEntry* out, u32 cap);

// Cache file: one line per model, "<account>\t<id>\t<name>\t<context>\t<max_output>\n".
struct CatalogCacheRow {
    u32 account;
    ModelInfo m;
};
void catalog_cache_write(u32 account, const ModelInfo* rows, u32 count, Vec<char>* out);
// Appends every well-formed line (bad lines are skipped; at most max_rows rows).
void catalog_cache_parse(const char* text, u32 len, Vec<CatalogCacheRow>* out, u32 max_rows);
