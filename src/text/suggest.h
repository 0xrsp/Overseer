#pragma once
// Suggested replies (DESIGN.md §12): an agent may end its last message with
//     <suggested-replies>
//     Merge into dev
//     Commit to a new branch
//     </suggested-replies>
// The chat hides the block and shows its lines as buttons above the composer; a click sends that line as the
// user's next message. Pure: tested with byte strings.
#include "zc/vec.h"

constexpr u32 SUGGEST_MAX = 5;          // buttons shown; further lines are ignored
constexpr u32 SUGGEST_LEN = 160;        // bytes per reply incl. NUL; longer lines are dropped, not cut

struct Suggestions {
    u32 count;
    char items[SUGGEST_MAX][SUGGEST_LEN];
};

// Length of the part of `text` to show: everything before a trailing suggestions block (the block starts a line
// and only whitespace follows its closing tag, or it has none yet), without the blank lines before it. While
// `streaming`, an unfinished opening tag at the end ("<sugg") is hidden too. No block: `len`.
u32 suggest_visible_len(const char* text, u32 len, bool streaming);
// The replies of the trailing block of `text` (bullets / numbers / quotes around a line are dropped; blank,
// overlong, duplicate and generic no-op lines are skipped). False when there is no block or it holds no usable line.
bool suggest_parse(const char* text, u32 len, Suggestions* out);
// The rule telling the agent about the block, as a markdown section ("# Suggested replies" + text), appended to
// out. `heading` = "#" / "##".
void suggest_rule_text(const char* heading, Vec<char>* out);
