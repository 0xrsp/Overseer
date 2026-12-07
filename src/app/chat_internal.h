#pragma once
// Shared by the chat panel files (app/chat_*.cpp). Not for other areas.
#include "app/chat_view.h"
#include "imgui.h"
#include "llm/stream.h"

// One message as the renderer sees it: a transcript message or the live stream.
struct ChatPart {
    u8 kind, flags;         // PartKind / PartFlags
    bool open;              // live: block still streaming
    const char* text;
    u32 text_len;
    const char* id;         // tool call / result id
    const char* name;       // tool name / attachment name
    const char* data;       // image / document: base64 (null for the live stream)
    const char* args;       // tool call arguments (JSON)
    u32 args_len;
    u64 key;                // stable per part: md cache, expand state
    u32 seq;                // position in the shown sequence: transcript part index, then the live blocks (~0u = none)
};

struct ChatMsg {
    u8 role, stop;
    bool live;              // being streamed
    u32 index;              // transcript message index (~0u for the live one)
    const char* model;
    Usage usage;
    u64 time_ms;
    u8 effort, provider;    // Effort the reply ran at (EFF_DEFAULT = not recorded), Provider
    u32 account;
    const ChatPart* parts;
    u32 part_count;
};

struct ChatState {
    const Transcript* transcript;       // null -> demo
    const StreamAccum* live;
    bool running;
    ChatSendFn send_fn;
    void* send_user;
    void (*stop_fn)(void*);
    void* stop_user;
    ChatComposerModel model;
    bool scroll_bottom;
    u32 gen;                // bumps when the transcript is replaced (cache keys)
};
ChatState* chat_state();
const Transcript* chat_transcript();    // set one or the demo
const StreamAccum* chat_live();
bool chat_running();

// Layout metrics shared by the message files (pixels, from the current font size).
struct ChatMetrics {
    f32 size, small;        // body / small text
    f32 line_h, small_h;
    f32 pad;                // generic inner padding
    f32 gap;                // between parts of a message
};
ChatMetrics chat_metrics();

// Draws (or measures) a message at pos within width. Returns its height (0 = nothing visible).
f32 chat_msg_draw(const ChatMsg* m, ImVec2 pos, f32 width, bool measure);
// Tool call row with its result; expandable. `res`: the result from the same message (harness rows, paired with
// tool_pair), else null: looked up by id in the transcript (native: the next user message) / the live stream.
f32 chat_tool_draw(const ChatPart* call, const ChatPart* res, bool live, ImVec2 pos, f32 width, bool measure);
// Orphan tool result (no call found) as its own row.
f32 chat_result_draw(const ChatPart* res, ImVec2 pos, f32 width, bool measure);
// True when a tool result has a matching call (so the result row is drawn there instead).
bool chat_result_has_call(const char* id);

// ---- tool call runs (chat_runs.cpp) ----

// Tool calls in a row (llm/tool_runs.h) fold into one group row, across messages and into the live stream.
struct ChatRun {
    u32 first, last;        // seq of the first / last call
    u32 calls;
    u64 key;                // expand state; from the first call's id, so it survives the live stream's commit
};
// The run whose span holds `seq` (false = none).
bool chat_run_find(u32 seq, ChatRun* out);
// The part at `seq` (transcript or live stream; chat_view.cpp). False when out of range.
bool chat_seq_part(u32 seq, ChatPart* out);
ChatMsg chat_msg_view(const Transcript* t, u32 i);
ChatMsg chat_live_view(const StreamAccum* a);
// Group header row of a run: status, call count, tool names; click toggles (chat_tools.cpp).
f32 chat_run_draw(const ChatRun* r, ImVec2 pos, f32 width, bool measure);
// Message heights changed outside the drawn ones (a run spanning messages was toggled): re-measure all.
void chat_layout_invalidate();
// The assistant message footer (model, usage, stop reason) is shown.
bool chat_footer_shown(u8 stop, const char* model, u64 output);

// Expand / collapse state per part key.
bool chat_part_open(u64 key);
void chat_part_toggle(u64 key);     // drawn messages are re-measured every frame, so no invalidation needed
u32 chat_open_gen();                // bumps when any part or run expand state toggles

// Shared text formatting for chat_message / chat_tools and chat_find indexing.
struct ChatToolTexts {
    char title[200];
    const char* summary;            // "" when absent or equal to title
    const char* input;              // pretty JSON (set when include_body)
    u32 input_len;
    const char* output;             // result text (set when include_body)
    u32 output_len;
    bool has_result;
};
void chat_tool_texts(const ChatPart* call, const ChatPart* paired_res, bool live, bool include_body, ChatToolTexts* out);
void chat_result_texts(const ChatPart* res, bool include_body, ChatToolTexts* out);

struct ChatRunTexts {
    char title[48];
    char running_name[200];         // non-empty only when running && !open
    char summary[320];              // running arg summary (when running && !open) or grouped tool list
    u8 status;
    bool running_closed;
};
void chat_run_texts(const ChatRun* r, bool open, ChatRunTexts* out);
void chat_app_note_texts(const ChatPart* p, char* label, u32 label_cap, const char** body, u32* body_len,
                         bool* out_instr = nullptr, bool* out_ci = nullptr);
void chat_attachment_label(const ChatPart* p, char* out, u32 cap);
bool chat_part_is_thumb(const ChatPart* p, f32 width);
const u32* chat_msg_pairs(const ChatMsg* m);

// Composer at the bottom of the panel. chat_composer_height first (to size the message list), then draw.
f32 chat_composer_height(f32 width, f32 max_h);
void chat_composer_draw(f32 width, f32 height);
void chat_composer_focus();                         // focus the input on the next frame
// The composer text, for the drafts (chat_drafts.cpp): blank = only whitespace; swap exchanges the buffer with
// `other` (NUL-terminated or never used) and drops the input's edit state.
bool chat_input_blank();
void chat_input_clear();
void chat_input_swap(Vec<char>* other);

// ---- composer attachments (chat_attach.cpp) ----

struct AttachFile;
constexpr u32 CHAT_ATT_MAX = 16;
u32 chat_att_count();
AttachFile* chat_att_list();                        // chat_att_count() entries
void chat_att_remove(u32 i);
void chat_att_forget();                             // after the send handler took them (moved out, not freed)
void chat_att_swap(AttachFile* other, u32* other_count);    // exchanges the list with CHAT_ATT_MAX others (drafts)
// Moves up to CHAT_ATT_MAX attachments into the composer (frees any that don't fit, zeroes `list`).
void chat_att_restore(AttachFile* list, u32 count);
bool chat_att_add_path(const char* path);           // file / folder; flashes why on failure
// A file / folder as the composer loads it (agent/attach.h; images over the limit re-encoded smaller through WIC),
// into `out` without touching the composer's list. Any thread. False with err on failure.
bool chat_att_load(const char* path, AttachFile* out, char* err, u32 cap);
void chat_att_pick();                               // file picker (multi-select)
// Pastes into this ImGui item (the composer input) go through the attachment check first: files copied in
// Explorer, images and long text become attachments, short text is pasted as usual.
void chat_att_paste_target(u32 imgui_id);
// Tooltip with the first lines of a text.
void chat_text_preview_tooltip(const char* text);

// Simple bounded string helpers for labels.
void chat_fmt_tokens(char* out, u32 cap, u64 n);    // 1234 -> "1.2k"

// ---- session wiring (chat_session.cpp, chat_tabs.cpp, chat_selectors.cpp, chat_rewind.cpp) ----

struct AgentSession;
struct SubagentView;
// Tab strip of the open sessions (select, close, new). Draws nothing when none is open.
void chat_tabs_draw();
// Locks the active session and points the view at it (or the demo). False: nothing to show.
bool chat_session_begin();
// Unlocks and runs the actions queued while drawing.
void chat_session_end();
AgentSession* chat_session_current();               // locked session between begin / end; null in demo mode
// The subagent shown in place of the chat (app/subagents.h), locked between begin / end; null: the chat itself.
const SubagentView* chat_subview();
// Subagent view: the bar above its transcript (back to the chat, what it is, its status) and Esc to go back
// (chat_subagents.cpp).
f32 chat_subview_header_height();
void chat_subview_header_draw(f32 width, f32 height);
void chat_subview_escape();
// "N subagents working" above the status line: click unfolds the list, a row opens that subagent (0 = none running).
f32 chat_subs_height(f32 width);
void chat_subs_draw(f32 width, f32 height);
// Runs a subagent-row click deferred past chat_session_end() so state_open_session never runs under the read lock.
void chat_subs_flush();
void chat_empty_draw();                             // no session: add-a-project / new-session prompts
// Todo list pinned above the transcript (0 = none).
f32 chat_todos_height(f32 width);
void chat_todos_draw(f32 width, f32 height);
// Background tasks (the agent's background shells) under the todo list (0 = none; chat_bgjobs.cpp).
f32 chat_bgjobs_height(f32 width);
void chat_bgjobs_draw(f32 width, f32 height);
// Queued prompts above the status line, with Send now / Remove (0 = none; chat_queue.cpp).
f32 chat_queue_height(f32 width);
void chat_queue_draw(f32 width, f32 height);
// Pull requests the agent opened and their CI, above the suggested replies (0 = none; chat_prs.cpp, agent/prwatch.h).
f32 chat_prs_height(f32 width);
void chat_prs_draw(f32 width, f32 height);
// Suggested replies above the composer: buttons from the agent's last message once its turn ended (0 = none;
// chat_suggest.cpp, text/suggest.h).
f32 chat_suggest_height(f32 width);
void chat_suggest_draw(f32 width, f32 height);
// Status line above the composer (0 = none).
f32 chat_status_height();
void chat_status_draw(f32 width, f32 height);
// The composer's context ring: how full the shown session's context is, 0..1 (0 = not reported yet); < 0 = no
// ring (no session). chat_usage_tooltip: its hover details (context, plan windows, session tokens, rate limits).
f32 chat_context_fill();
void chat_usage_tooltip();
// No usable account: the composer is replaced by an "Add an account" box.
bool chat_composer_blocked();
f32 chat_blocked_height();
void chat_blocked_draw(f32 width, f32 height);
// Composer selectors from the session settings (before drawing) and the user's picks (after).
void chat_selectors_begin(AgentSession* s);
void chat_selectors_end(AgentSession* s);
// Right click on a user message opens its menu (Rewind to here…); popups drawn by chat_rewind_draw.
void chat_msg_menu_request(u32 msg);
// Opens confirmation to unsend a message when files were edited after it (takes ownership of `atts`).
void chat_unsend_confirm(AgentSession* s, u32 msg, const char* text, AttachFile* atts, u32 att_count,
                         u32 file_count, const char* files, u32 files_bytes);
void chat_rewind_draw();
// Restores unsent text + attachments into `project/id`'s composer (when shown) or its draft (takes ownership of `atts`).
void chat_draft_restore(const char* project, const char* id, const char* text, AttachFile* atts, u32 att_count);
