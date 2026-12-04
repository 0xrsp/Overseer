#pragma once
// Pure helpers for the session UI (no Windows / ImGui), shared by the Projects, Chat and Changes panels. The tests
// don't link the GUI, so tests/test_session_ui.cpp compiles session_ui_fmt.cpp itself.
#include "core/vec.h"

struct Transcript;

// "just now", "5 min ago", "3 h ago", "yesterday", "4 d ago", "12 Mar", "12 Mar 2025" (local time).
void sui_relative_time(u64 now_ms, u64 then_ms, char* out, u32 cap);
// Estimated cost: "$0.42", "<$0.01", "$12.30", "$1,234"; "" for 0.
void sui_cost(u64 micro_usd, char* out, u32 cap);
// Case-insensitive (ASCII) substring match; an empty query matches everything.
bool sui_title_matches(const char* title, const char* query);

// Efforts set in `mask` (bit per Effort), ascending. Returns the count (≤ 8).
u32 sui_effort_items(u8 mask, u8 out[8]);
const char* sui_effort_label(u8 effort);    // "None" .. "Max"; "Default" for EFF_DEFAULT
const char* sui_mode_label(u8 mode);        // "Plan", "Ask", "Auto-edit", "Full"
const char* sui_mode_tip(u8 mode);
const char* sui_provider_label(u8 provider);    // "Anthropic", "OpenAI", ...

// A user message that carries the user's own text (not only tool results / notices): rewind targets.
bool sui_is_prompt_msg(const Transcript* t, u32 msg);
// The user text of a message (text parts joined by blank lines, attached files left out), appended to out
// (NUL-terminated).
void sui_msg_text(const Transcript* t, u32 msg, Vec<char>* out);
// Index of the last prompt message, ~0u when none.
u32 sui_last_prompt(const Transcript* t);
// Files the file-writing tool calls after message `keep` name (model-supplied paths as given), NUL-separated and
// de-duplicated. Returns the count.
u32 sui_rewind_files(const Transcript* t, u32 keep, Vec<char>* out);

// Pretty-printed JSON (2-space indent) appended to out, or the text verbatim when it doesn't parse.
void sui_json_pretty(const char* json, u32 len, Vec<char>* out);
