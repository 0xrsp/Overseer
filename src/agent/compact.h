#pragma once
// Conversation compaction (DESIGN.md §6), the pure part: when to compact, the summary request, the summary message.
// The loop side (compact_run.cpp) sends the request with the session's account / model and swaps the transcript.
//
// After a compaction the transcript starts with one ROLE_USER "summary message":
//   PART_NOTICE  text "Conversation compacted ...", id "compaction", args = marker JSON
//                {"users":<n>,"messages":<n>,"archive":"<file>","focus":"...","todos":[{"content","status"}...]}
//                (UI only, never sent to a model)
//   PART_TEXT    "[Summary of the earlier conversation]\n<summary>" (+ a "continue" line after a mid-turn compaction)
// `users` = user messages the summary replaced, counting earlier compactions, so checkpoint turns stay monotonic
// (compact_user_count); `todos` = the todo list at that point (restored on reopen when no later todo_write).
// The summary replaces every earlier message, so tool call / result pairs can't be split.
#include "core/json.h"
#include "llm/transcript.h"

constexpr f32 COMPACT_THRESHOLD = 0.85f;            // of ModelCaps.context
constexpr u32 COMPACT_SUMMARY_MAX = 256 * 1024;     // bytes of summary kept
constexpr const char* COMPACT_MARKER_ID = "compaction";
constexpr const char* COMPACT_SUMMARY_HEAD = "[Summary of the earlier conversation]\n";

// Tokens the response's request + output occupied (input incl. cache, + output) vs the context window.
bool compact_over(const Usage* u, u32 context);
// System prompt of the summary request.
const char* compact_system_prompt();
// Bytes of conversation text the request may carry for a model with `context` tokens (bounded).
u32 compact_budget(u32 context);
// The summary request's user message: instructions (+ focus) and the first `count` messages as plain text
// (thinking / images / notices left out, tool arguments and results cut, the middle left out beyond max_bytes).
void compact_request_text(const Transcript* t, u32 count, const char* focus, u32 max_bytes, Vec<char>* out);

// The summary message (appended to `out`, normally empty). `todos_json` = a JSON array or null. Returns the
// message index (~0u on failure).
struct CompactMarker {
    u32 users;                      // user messages summarized (incl. earlier compactions)
    u32 messages;                   // messages summarized
    const char* archive;            // file the full history was kept in ("" = none)
    const char* focus;              // "" = none
    const char* todos_json;         // JSON array or null
};
u32 compact_build(Transcript* out, const char* summary, u32 summary_len, u32 account, const CompactMarker* mk, bool mid_turn);
// Message `msg` is a summary message: its marker's args JSON is parsed into `doc` (root object). False otherwise.
bool compact_marker_parse(const Transcript* t, u32 msg, JsonDoc* doc);
// User messages among the first `count`, counting those compactions replaced (checkpoint turn base).
u32 compact_user_count(const Transcript* t, u32 count);
