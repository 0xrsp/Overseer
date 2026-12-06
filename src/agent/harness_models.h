#pragma once
// Harness internals without agent/loop_internal.h (see harness_internal.h): the per-account options cache
// (harness_models.cpp, persisted in harness_models.tsv in the data folder), the per-harness run status, and the
// ACP session id kept beside a session's checkpoints (harness_store.cpp).
#include "acp/acp.h"
#include "agent/harness.h"

void hmodels_store(u32 account, u8 harness, const AcpAgentInfo* a, const AcpSessionInfo* info);
// The cached options file of the data folder (tests point paths elsewhere); loaded on first use.
void hmodels_reload();
// Pure: options from what the agent advertised (account / harness / time not set).
void hmodels_from_session(const AcpAgentInfo* a, const AcpSessionInfo* info, HarnessOptions* out);

void hrun_note_agent(u8 harness, const AcpAgentInfo* a);
void hrun_note_error(u8 harness, const char* msg);

bool hstore_load(const char* session_id, u32 account, u8 harness, char* acp_sid, u32 cap);
void hstore_save(const char* session_id, u32 account, u8 harness, const char* acp_sid);
void hstore_clear(const char* session_id);
