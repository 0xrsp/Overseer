#include "llm/tool_pair.h"
#include "llm/transcript.h"
#include <string.h>

void tool_pair(const ToolPairPart* parts, u32 n, u32* pair) {
    for (u32 i = 0; i < n; ++i) pair[i] = ~0u;
    for (u32 i = 0; i < n; ++i) {
        const ToolPairPart* c = &parts[i];
        if (c->kind != PART_TOOL_CALL || !c->id || !c->id[0]) continue;
        bool dup = false;       // a second call with the same id: the first one owns the results
        for (u32 k = 0; k < i && !dup; ++k) dup = parts[k].kind == PART_TOOL_CALL && parts[k].id && !strcmp(parts[k].id, c->id);
        if (dup) continue;
        for (u32 k = 0; k < n; ++k) {
            const ToolPairPart* r = &parts[k];
            if (r->kind != PART_TOOL_RESULT || !r->id || strcmp(r->id, c->id)) continue;
            pair[k] = i;
            pair[i] = k;        // the last one wins
        }
    }
}
