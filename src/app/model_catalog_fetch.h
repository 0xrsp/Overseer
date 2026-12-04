#pragma once
// Background model-list request (one worker thread per job): the adapter's auth headers + models_path, following
// `next` pages (bounded). Used by the catalog refresh and the accounts manager's Test button. The API key is copied
// into the job and wiped when the request is done.
#include "core/vec.h"
#include "llm/provider.h"

enum ModelFetchState : u8 { FETCH_RUNNING = 1, FETCH_OK = 2, FETCH_FAILED = 3 };

struct ModelFetch;

// key may be "" (OpenAI-compatible servers without auth); base_url "" = the adapter default. Null when it couldn't
// start (reason in err).
ModelFetch* model_fetch_start(u8 provider, const char* base_url, const char* key, char* err, u32 cap);
u8 model_fetch_state(const ModelFetch* f);                  // ModelFetchState
// Valid once the state is FETCH_OK / FETCH_FAILED (UI thread).
const Vec<ModelInfo>* model_fetch_models(const ModelFetch* f);
const char* model_fetch_error(const ModelFetch* f);
// Drops the caller's reference (a running request is cancelled); f must not be used afterwards.
void model_fetch_release(ModelFetch* f);
