#pragma once
// Tool call ↔ result pairing inside one message's parts, by id. Harness sessions keep both the call and its
// result in the same assistant message (display-only PF_SERVER_TOOL parts); the chat view draws them as one row.
#include "core/types.h"

struct ToolPairPart {
    u8 kind;            // PartKind
    const char* id;     // call / result id (null or "" = never paired)
};

// pair[i] = the partner's index in parts (~0u = none). A call pairs with the LAST result carrying its id (an agent
// may report a tool's output more than once); every result whose id has a call points at that call (the first).
void tool_pair(const ToolPairPart* parts, u32 n, u32* pair);
