#pragma once
// Pure search over rendered chat content (markdown documents and plain / code strings).
// No Win32 / ImGui dependencies; tested in tests/test_chat_search.cpp.
#include "text/markdown.h"
#include "zc/vec.h"

constexpr u32 CHAT_MATCH_LIVE = ~0u;
constexpr u32 CHAT_SEARCH_MAX_MATCHES = 32768;

// Within one message part slot, sub-targets are ordered top-to-bottom as drawn on screen.
enum ChatMatchSub : u8 {
    CHAT_SUB_RUN_TITLE = 0,     // ChatRun group header ("2 tool calls")
    CHAT_SUB_RUN_SUMMARY = 1,   // ChatRun group tool names ("edit_file · run_tests")
    CHAT_SUB_HEAD = 2,          // fold / tool row header title ("Thinking", tool name, app-note header)
    CHAT_SUB_SUMMARY = 3,       // tool row one-line argument summary
    CHAT_SUB_MAIN = 4,          // markdown blocks (MdDoc) or notice plain text
    CHAT_SUB_TOOL_INPUT = 5,    // expanded tool Input (pretty JSON)
    CHAT_SUB_TOOL_OUTPUT = 6,   // expanded tool / orphan result Output
    CHAT_SUB_ATTACHMENT = 7,    // attachment chip name
};

struct ChatMatch {
    u32 msg;        // transcript message index, or CHAT_MATCH_LIVE (~0u) for the live stream
    u32 part;       // visual part slot inside the message
    u8  sub;        // ChatMatchSub
    u8  pad[3];
    u32 block;      // MdDoc block id when sub == CHAT_SUB_MAIN on markdown, else 0
    u32 start;      // inclusive UTF-8 byte offset in that target's logical text
    u32 end;        // exclusive UTF-8 byte offset in that target's logical text
};

// Appends non-overlapping matches of `query[0..qlen)` in `text[0..len)` (capped at CHAT_SEARCH_MAX_MATCHES).
void chat_search_text(const char* text, u32 len, const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                      u32 msg, u32 part, u8 sub, u32 block, Vec<ChatMatch>* out);

// Walks `doc` in exact md_draw block order (paragraphs, headings, code blocks, quotes, lists, table cells),
// concatenating inline spans (MD_SOFTBREAK -> ' ', MD_HARDBREAK -> '\n') per leaf block so matches spanning
// styled runs or soft-wrapped lines are found at exact block byte offsets. `scratch` is reused without freeing.
void chat_search_md(const MdDoc* doc, const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                    u32 msg, u32 part, Vec<char>* scratch, Vec<ChatMatch>* out);

// Leaf block ids of `doc` in the order chat_search_md searches them (`out` is overwritten).
void chat_search_md_leaves(const MdDoc* doc, Vec<u32>* out);

// Extracts the logical text of leaf block `block_id` in `doc` (the exact bytes chat_search_md searches).
bool chat_search_md_block_text(const MdDoc* doc, u32 block_id, Vec<char>* scratch,
                               const char** out_text, u32* out_len);

// Builds a single-line UTF-8 context snippet around [match_start, match_end) in text[0..len), collapsing
// whitespace and trimming long lines with "…". Sets [*hl_start, *hl_end) to the matched byte range in `out`.
void chat_search_snippet(const char* text, u32 len, u32 match_start, u32 match_end,
                         char* out, u32 cap, u32* hl_start, u32* hl_end);

// Steps `current` forward or backward with wrap-around; returns -1 when `count == 0`.
i32 chat_search_step(u32 count, i32 current, bool forward);

// Compares two match locations in top-to-bottom reading order (CHAT_MATCH_LIVE sorts after all transcript messages).
int chat_match_cmp(const ChatMatch& a, const ChatMatch& b);

// Binary-searches sorted `matches[0..count)` for the slice [*first, *end) belonging to `msg`.
void chat_match_msg_range(const ChatMatch* matches, u32 count, u32 msg, u32* first, u32* end);

// Picks the first match at or after `anchor` (wrapping to 0 if all matches precede `anchor`), or -1 when `count == 0`.
i32 chat_search_pick_from(const ChatMatch* matches, u32 count, const ChatMatch& anchor);
