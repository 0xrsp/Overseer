#pragma once
// Provider-neutral stream events. Each adapter turns its SSE events into these (llm/provider.h); the agent loop
// feeds them to a StreamAccum, which the UI reads live and which is committed into the Transcript at the end.
//
// Event rules adapters follow:
// - SEV_START once (text = model id, id = response id when known).
// - Every content piece is a block with an adapter-assigned `index`, unique within the response:
//   SEV_BLOCK_START (part_kind; tool calls: id + name) → SEV_DELTA* (text / thinking text / tool args JSON
//   chunks) and SEV_OPAQUE* (signature / encrypted reasoning / thought_signature chunks, appended) → SEV_BLOCK_STOP.
//   Blocks may interleave. A provider that delivers whole objects (Gemini functionCall) emits START + one DELTA
//   + STOP in a row.
// - SEV_USAGE any number of times: non-zero fields replace the accumulated values.
// - SEV_STOP once with `stop` (StopReason) when the response completed.
// - SEV_ERROR (text = message, status = HTTP status or 0, retryable) instead of / after a partial response.
#include "llm/transcript.h"

enum StreamEvKind : u8 { SEV_START, SEV_BLOCK_START, SEV_DELTA, SEV_OPAQUE, SEV_BLOCK_STOP, SEV_USAGE, SEV_STOP, SEV_ERROR };

struct StreamEvent {
    u8 kind;                // StreamEvKind
    u8 part_kind;           // BLOCK_START: PartKind
    u8 flags;               // BLOCK_START: PartFlags (PF_REDACTED, PF_SERVER_TOOL)
    u8 stop;                // STOP: StopReason
    u32 index;              // block index
    const char* text;       // DELTA / OPAQUE / START (model) / ERROR (message); not NUL-terminated: use len
    u32 len;
    const char* id;         // BLOCK_START: tool call id; START: response id (NUL-terminated or null)
    const char* name;       // BLOCK_START: tool name (NUL-terminated or null)
    Usage usage;            // USAGE
    u32 status;             // ERROR: HTTP status (0 = transport / parse error)
    bool retryable;         // ERROR: 429 / 5xx / overloaded / connection reset
};

struct StreamSink {
    void* user;
    void (*fn)(void* user, const StreamEvent* ev);
};
inline void sink_emit(const StreamSink* s, const StreamEvent* ev) { s->fn(s->user, ev); }

// ---- accumulator -----------------------------------------------------------------------------------------

constexpr u32 STREAM_MAX_BLOCKS = 128;
constexpr u32 STREAM_MAX_BLOCK_BYTES = 16u * 1024 * 1024;

struct StreamBlock {
    u32 index;
    u8 kind, flags;
    bool open;
    Vec<char> text;         // NUL-terminated after every append (live display)
    Vec<char> opaque;
    char id[128];
    char name[128];
};

struct StreamAccum {
    StreamBlock blocks[STREAM_MAX_BLOCKS];   // in first-seen order
    u32 count;
    Usage usage;
    u8 stop;                // STOP_NONE until SEV_STOP / SEV_ERROR
    bool started, error, retryable;
    u32 status;
    char model[96];
    char response_id[128];
    char error_msg[1024];
    u32 dropped;            // blocks / bytes dropped for limits
};

void accum_init(StreamAccum* a);
void accum_free(StreamAccum* a);
void accum_on_event(StreamAccum* a, const StreamEvent* ev);
inline StreamSink accum_sink(StreamAccum* a) {
    return StreamSink{ a, [](void* u, const StreamEvent* ev) { accum_on_event((StreamAccum*)u, ev); } };
}
// Appends one ROLE_ASSISTANT message with every block (first-seen order; unclosed blocks get PF_PARTIAL), usage,
// stop and model. `provider` tags the parts' opaque blobs. Returns the message index (~0u on failure).
u32 accum_commit(const StreamAccum* a, Transcript* t, u8 provider, u32 account);
