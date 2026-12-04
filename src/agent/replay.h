#pragma once
// Replay transport (GUI screenshots, offline dev): instead of HTTP, request N of a session (N = assistant
// messages so far + 1) streams "<dir>\<N>.sse" (or the highest-numbered file below N) to the adapter in small
// chunks with ~15 ms gaps, so it looks like a live stream. No secret is needed and nothing leaves the machine.
//   - per account: base_url "replay:<dir>"
//   - process-wide: agent_set_replay_dir(dir) forces it for every account (--fake-provider)
// The recording's format picks the adapter (Anthropic / OpenAI Responses / Gemini / chat completions), falling
// back to the account's provider. tests/data/loop/replay/ has Anthropic recordings: 1.sse (text + a `read` call),
// 2.sse (final markdown answer).
#include "core/vec.h"

struct Account;

// Call before sessions start (UI thread); null / "" turns it off.
void agent_set_replay_dir(const char* dir);

// ---- loop internals ----
// Replay folder for an account (forced dir, else "replay:" base_url); false when it uses HTTP.
bool replay_dir_for(const Account* a, char* out, u32 cap);
// Loads recording `n` (falls back to the nearest lower number). False with a message when none exists.
bool replay_load(const char* dir, u32 n, Vec<char>* out, char* err, u32 cap);
// Provider (llm/ids.h) whose SSE format the recording is in; PROV_NONE when unknown.
u8 replay_sniff(const char* text, u32 len);
constexpr u32 REPLAY_CHUNK = 96;
constexpr u32 REPLAY_GAP_MS = 15;
