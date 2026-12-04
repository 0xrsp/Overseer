#pragma once
// CDP message envelope scanner (pure): finds the top-level members of a DevTools protocol message without
// parsing the (possibly multi-MB) payload. Replies: {"id":N,"result":{...}} / {"id":N,"error":{...}};
// events: {"method":"X.y","params":{...}}.
#include "core/types.h"

struct CdpSpan {
    u32 off, len;               // raw JSON text of the value; len 0 = member absent
};

struct CdpMsg {
    bool has_id;
    u64 id;
    CdpSpan method;             // string contents (between the quotes, escapes left as they are)
    CdpSpan result, error, params;
    CdpSpan session_id;         // "sessionId" string contents (flattened target sessions)
};

// False when `s` isn't a JSON object (malformed / truncated / nested deeper than 256).
bool cdp_msg_parse(const char* s, u32 len, CdpMsg* out);

// Skips one JSON value starting at s[i] (after whitespace). Returns the index after it, or ~0u when malformed.
u32 json_skip_value(const char* s, u32 len, u32 i);
