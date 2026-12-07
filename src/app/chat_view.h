#pragma once
// The "Chat" panel: a Transcript (user bubbles, assistant markdown, collapsed thinking, tool calls as compact rows
// with their results, notices, per-message footers) plus the live StreamAccum of the reply being streamed, and the
// composer (input, Send / Stop, [account] [model] [effort] [mode] selectors).
//
// Wiring (app/chat_session.cpp): the active session's transcript / live stream are set each frame under its read
// lock, the composer model is filled from the accounts / model catalog. With no session the panel shows prompts to
// add a project / start a session, or the demo transcript (app/demo_transcript.h) when ADE_DEMO_* is set.
#include "zc/types.h"

struct Transcript;
struct StreamAccum;

// ---- composer model --------------------------------------------------------------------------------------

constexpr u32 CHAT_SEL_ITEMS = 48;
constexpr u32 CHAT_SEL_LABEL = 80;

enum ChatSelKind : u8 { CHAT_SEL_ACCOUNT, CHAT_SEL_MODEL, CHAT_SEL_EFFORT, CHAT_SEL_MODE, CHAT_SEL_COUNT };

// A tagged fill ring in a closed chip ("5h ◔"): a plan window's use.
constexpr u32 CHAT_CHIP_RINGS = 3;
struct ChatChipRing {
    char tag[16];
    f32 pct;                    // used, 0..100
};

// One dropdown. The owner fills labels / enabled / count / selected; the panel sets `selected` and `changed` when
// the user picks an item (the owner clears `changed` after reacting).
struct ChatSelector {
    char labels[CHAT_SEL_ITEMS][CHAT_SEL_LABEL];
    bool enabled[CHAT_SEL_ITEMS];
    u32 count;
    u32 selected;
    bool changed;
    bool hidden;                // not shown (e.g. no effort control for this model)
    char tooltip[320];          // hover help for the dropdown; empty = none
    const char* tips[CHAT_SEL_ITEMS];   // per-item hover help (static strings); null = none
    char hints[CHAT_SEL_ITEMS][48];     // dim text right of an item in the open list (usage); "" = none
    char preview[CHAT_SEL_LABEL];       // the closed chip's text in place of the selected label; "" = the label
    ChatChipRing rings[CHAT_CHIP_RINGS];    // drawn after the closed chip's text (plan windows)
    u32 ring_count;
};

struct ChatComposerModel {
    ChatSelector sel[CHAT_SEL_COUNT];   // indexed by ChatSelKind
    char placeholder[128];              // input hint; empty = default
    bool input_disabled;                // e.g. no account configured
};

// Replaces the items of a selector (labels copied, all enabled), selecting `selected` (clamped).
void chat_selector_set(ChatSelector* s, const char* const* labels, u32 count, u32 selected);

// ---- wiring ----------------------------------------------------------------------------------------------

// The transcript to show (null = demo). Read every frame on the UI thread; append-only changes are picked up
// automatically, any other change (truncate, different transcript) needs chat_transcript_reset.
void chat_set_transcript(const Transcript* t);
// The shown transcript was truncated / replaced in place: drop cached layout and expand state.
void chat_transcript_reset();
// Replaces the composer text (e.g. the prompt of a rewound message) and focuses the input.
void chat_set_input(const char* text);
// Composer drafts per session (chat_drafts.cpp): the shown session changed (null / "" = none), so the composer's
// text and attachments are kept for the old one and the new one's come back. Called by the session wiring.
void chat_draft_switch(const char* project, const char* id);
// The session has a draft (typed text or attachments; the shown one's is the composer itself).
bool chat_draft_has(const char* project, const char* id);
// Forgets a session's draft (it was deleted); clears the composer when it is the shown one.
void chat_draft_drop(const char* project, const char* id);
// The session moved to another project: its draft goes along.
void chat_draft_move(const char* project, const char* id, const char* to_project);
// The reply being streamed (null = none) and whether a turn is running (Send becomes Stop).
void chat_set_live(const StreamAccum* live, bool running);
// Enter / Send: called with the input text (UTF-8, NUL-terminated) and the attached files; the panel clears the
// input afterwards. The handler returns true when it took the attachments (moved out; the panel then forgets them
// without freeing), false to leave them in the composer (e.g. a slash command).
// No handler: the text is appended as a user message to the demo transcript.
struct AttachFile;
typedef bool (*ChatSendFn)(void* user, const char* text, AttachFile* atts, u32 att_count);
void chat_set_send_handler(ChatSendFn fn, void* user);
void chat_set_stop_handler(void (*fn)(void* user), void* user);
ChatComposerModel* chat_composer_model();
// Scrolls to the newest message on the next frame (e.g. after switching sessions).
void chat_scroll_to_bottom();
// Attaches a local file or folder path to the composer (flashes a status message on failure).
bool chat_attach_path(const char* path);
