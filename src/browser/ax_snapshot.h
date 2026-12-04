#pragma once
// Compact accessibility snapshot (pure) from a CDP Accessibility.getFullAXTree result, for the agent's
// browser_snapshot tool. One line per meaningful node, nesting by two-space indentation:
//
//   - heading "Sign in" [level=1] [ref=e12]
//   - textbox "Email" [required] [ref=e15]: ada@example.com
//   - combobox "Plan" [expanded] [ref=e19]: Pro
//     - option "Free" [ref=e21]
//     - option "Pro" [selected] [ref=e22]
//   - text: Forgot your password?
//
// Ignored nodes, InlineTextBox, unnamed generic / none containers and text repeating its parent's name are
// skipped (their children move up). [ref=eN] carries the node's backendDOMNodeId N (DOM.resolveNode /
// DOM.getBoxModel take it as backendNodeId), so refs stay valid while the DOM node lives.
#include "core/vec.h"

struct AxSnapshotOptions {
    u32 max_bytes = 48 * 1024;      // output budget; a "[snapshot truncated]" line marks the cut
    u32 max_depth = 48;             // deeper nodes are omitted
    u32 max_text = 160;             // names / values / text longer than this are cut with "…"
};

struct AxSnapshotStats {
    u32 nodes;                      // nodes in the input
    u32 lines;                      // lines written
    u32 refs;                       // lines with a ref
    bool truncated;
};

// `json`: the getFullAXTree "result" object ({"nodes":[...]}) or a whole reply ({"id":..,"result":{...}}).
// Appends the snapshot to `out` (NUL-terminated, the NUL not counted in out->count). False on malformed input
// (err set).
bool ax_snapshot_build(const char* json, u32 len, const AxSnapshotOptions* opt, Vec<char>* out, AxSnapshotStats* stats,
                       char* err, u32 err_cap);

// "e12", "[ref=e12]" or "ref=e12" → 12. False when it isn't a ref.
bool ax_ref_parse(const char* ref, u64* backend_node_id);
