#pragma once
// Neutral conversation transcript (DESIGN.md §6): flat tables + one string pool, append-only. Every provider adapter
// serializes it to its request format and every stream is committed into it (llm/stream.h).
//
// Conventions all adapters follow:
// - Tool results are PART_TOOL_RESULT parts in a ROLE_USER message (Anthropic's shape); adapters map them to
//   function_call_output items (OpenAI) / functionResponse parts (Gemini). Their `id` matches the call's `id`.
// - `opaque` blobs belong to `provider`: an adapter sends a part's opaque only when part.provider is its own
//   provider (signatures don't transfer across providers); foreign thinking parts are skipped entirely.
// - PART_NOTICE parts are UI-only (provider switch markers, errors) and never sent to a model.
// - Message parts are contiguous: parts are only ever added to the last message.
#include "core/strpool.h"
#include "core/vec.h"
#include "llm/ids.h"

enum Role : u8 { ROLE_USER, ROLE_ASSISTANT };

enum PartKind : u8 {
    PART_TEXT,              // text; name set = an attached text file (text starts "Attached file: <name>")
    PART_THINKING,          // text = visible thinking / reasoning summary; opaque = signature / encrypted content
    PART_TOOL_CALL,         // id, name, args (JSON text); opaque = e.g. Gemini thought_signature
    PART_TOOL_RESULT,       // id, text (result for the model); PF_ERROR
    PART_IMAGE,             // text = media type ("image/png"), data = base64, name = file name
    PART_DOCUMENT,          // text = media type ("application/pdf"), data = base64, name = file name
    PART_NOTICE,            // UI only
    PART_KIND_COUNT
};

enum PartFlags : u8 {
    PF_ERROR = 1,           // tool result is an error
    PF_REDACTED = 2,        // thinking was redacted: no text, opaque holds the provider's data
    PF_SERVER_TOOL = 4,     // provider-run tool (web search): call + result kept for replay / display only
    PF_PARTIAL = 8,         // stream ended before this block closed
    PF_APP_NOTE = 16,       // text the app wrote for the model (background task updates): sent like any text, shown
                            // as a compact row instead of the user's bubble
};

enum StopReason : u8 { STOP_NONE, STOP_END, STOP_TOOL_USE, STOP_MAX_TOKENS, STOP_REFUSAL, STOP_PAUSE, STOP_ERROR, STOP_CANCELLED };

struct Usage {
    u64 input;              // uncached input tokens
    u64 output;             // output tokens incl. reasoning
    u64 cache_read, cache_write;
    u64 reasoning;          // part of `output` that was reasoning (when reported)
};

struct Part {
    u8 kind, flags, provider, reserved;
    u32 text;               // strpool offsets (0 = empty)
    u32 id;
    u32 name;
    u32 args;
    u32 opaque;
    u32 data;
};

struct Msg {
    u8 role, provider, stop;
    u8 effort;              // Effort the reply ran at (assistant); EFF_DEFAULT = the model's / agent's own default
                            // or not recorded (older files)
    u32 account;            // account id that produced it (assistant) / sent it (user); 0 = none
    u32 model;              // strpool: model id (assistant)
    u32 first_part, part_count;
    u64 time_ms;            // unix ms
    Usage usage;
};

struct Transcript {
    Vec<Msg> msgs;
    Vec<Part> parts;
    StrPool pool;
};

void tr_free(Transcript* t);
inline const char* tr_s(const Transcript* t, u32 off) { return strpool_get(&t->pool, off); }
u32 tr_str(Transcript* t, const char* s, u32 len = 0xFFFFFFFFu);    // add to the pool

// Appends a message; returns its index (~0u when out of memory).
u32 tr_add_msg(Transcript* t, u8 role, u8 provider = PROV_NONE, u32 account = 0, const char* model = nullptr);
// Appends a zeroed part to message `msg`, which must be the last message. Null when out of memory or not last.
// The pointer is valid until the next tr_add_part.
Part* tr_add_part(Transcript* t, u32 msg, u8 kind);
// Helpers over tr_add_part.
bool tr_add_text(Transcript* t, u32 msg, const char* text, u32 len = 0xFFFFFFFFu);
bool tr_add_tool_call(Transcript* t, u32 msg, const char* id, const char* name, const char* args_json, u32 args_len = 0xFFFFFFFFu);
bool tr_add_tool_result(Transcript* t, u32 msg, const char* id, const char* text, u32 len, bool is_error);
bool tr_add_notice(Transcript* t, u32 msg, const char* text);

inline const Part* tr_part(const Transcript* t, u32 msg, u32 i) { return &t->parts.data[t->msgs.data[msg].first_part + i]; }
// Keeps the first `msg_count` messages (rewind). The pool keeps the dropped strings.
void tr_truncate(Transcript* t, u32 msg_count);
u64 tr_now_ms();
