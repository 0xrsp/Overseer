#pragma once
// Runtime chat session (DESIGN.md §6): one AgentSession per open conversation. The UI thread owns it and calls the
// sess_* functions; each running turn has one worker thread that builds the request, streams it, runs tools and
// loops until the model stops (or the user stops it). Persistence: session_store.h (one JSONL line per committed
// message). Implemented by the agent loop (src/agent/session*.cpp, loop*.cpp).
//
// Reading from the UI: sess_lock_read → read transcript / live stream / status / todos → sess_unlock_read. Every
// change on the worker calls the wake function (agent_set_wake) so the UI redraws.
//
// The system prompt is built once per session (project/prompt.h) and kept stable (prompt caching; newer Claude
// models reject old thinking blocks after a system / tool change). Instruction edits made mid-session reach the model
// as a short note in the next user message instead.
#include "acct/accounts.h"
#include "agent/perm.h"
#include "agent/prwatch.h"
#include "agent/ratelimit.h"
#include "agent/tool.h"
#include "llm/stream.h"
#include "project/session_store.h"

struct AgentSession;

// ---- process-wide ----

// Called (any thread) whenever a session changed; the app passes app_wake.
void agent_set_wake(void (*fn)());

// ---- per-turn context the app fills on the UI thread (copied by sess_send; pointers needn't outlive the call) ----

struct TurnContext {
    Account account;                // copy of the chosen account (secret read by the worker from Credential Manager)
    const char* root;               // project main root (normalized)
    const char* const* extra_roots;
    u32 extra_root_count;
    const PermRule* rules;          // global + project rules, parsed
    u32 rule_count;
    const char* global_instructions;    // instructions.md text ("" = none)
    const char* project_instructions;   // project saved instructions ("" = none)
    bool read_agents_md, read_claude_md, read_gemini_md;
    const char* bash_path;          // Git Bash or null
    const char* bin_dir;            // bundled programs or null
    const char* preamble_override;  // settings override of the app preamble, or null
    bool web_search;                // allow the provider's native web search
    bool use_worktrees;             // tell the agent to make code changes in a git worktree (project/worktrees.h)
    bool ai_title;                  // first send: ask a fast model to name the session (agent/title.h)
    bool watch_ci;                  // watch the CI of pull requests the agent opens (agent/prwatch.h)
    bool hide_browser;              // omit browser line from built-in preamble (browser panel unavailable)
    bool hide_peregrine;            // omit peregrine line from built-in preamble (server disabled)
};

struct SessionSettings {
    u32 account;                    // account id
    char model[96];
    u8 effort;                      // Effort (EFF_DEFAULT = model default)
    u8 mode;                        // PermMode
};

struct Attachment {                 // pasted / dropped file for the next user message
    const char* mime;               // "image/png", "application/pdf", "text/plain"
    const char* data_b64;           // base64 (images / PDFs)
    const char* text;               // text files: content (data_b64 null)
    const char* name;               // file name for display
};

// ---- status ----

enum SessState : u8 {
    SS_IDLE,
    SS_STREAMING,                   // request in flight / streaming
    SS_TOOLS,                       // running tool calls
    SS_PERMISSION,                  // waiting for sess_answer_permission
    SS_QUESTION,                    // waiting for sess_answer_question (ask_user tool)
    SS_RETRY_WAIT,                  // backing off after a retryable error (retry_at)
    SS_ERROR,                       // turn ended with an error (error text); idle otherwise
};

struct PermissionAsk {              // valid while state == SS_PERMISSION
    char tool[64];
    char summary[512];              // one line: "shell: npm test", "edit: src/app.cpp"
    char why[256];                  // perm_check reason
    char args_json[4096];           // arguments, possibly cut
};

struct QuestionAsk {                // valid while state == SS_QUESTION
    char question[2048];
    u32 option_count;
    char options[8][256];           // suggested answers (may be empty: free text)
    bool multiple;
};

struct SessStatus {
    u8 state;                       // SessState
    u32 turn;                       // turns started in this session
    char error[1024];               // SS_ERROR / last retryable error
    f64 retry_at;                   // timer_now() of the next attempt (SS_RETRY_WAIT)
    char running_tool[64];          // SS_TOOLS: tool being run
    char tool_output[4096];         // SS_TOOLS: tail of the running tool's live output (shell), NUL-terminated
    Usage usage_total;              // this session
    u64 cost_micro_usd;             // this session (estimate from ModelCaps prices)
    u32 queued;                     // user messages waiting for the current turn to end
    bool compacting;                // the conversation is being summarized (SS_STREAMING)
    u32 tr_gen;                     // bumped when the transcript is replaced / cut (compaction, rewind, retry):
                                    // a view caching per-message data must rebuild
    RateLimits limits;              // last rate-limit headers of this session's account (time_ms 0 = none yet)
    // Harness sessions: what the agent reported (0 / "" = nothing yet).
    u64 ctx_used, ctx_size;         // tokens in the context after the last update / the model's window
    u8 limit_status;                // PlanLimitStatus (acct/plan_usage.h) of the last rate-limit event
    char limit_type[32];            // its window ("five_hour", "seven_day", ...)
    f32 limit_pct;                  // its utilization in % (< 0 not sent)
    u64 limit_resets_ms;            // when it resets (unix ms; 0 not sent)
    char agent_effort[32];          // the agent's current thought level ("default", "high"; "" no effort option)
};

enum PermAnswer : u8 { PANS_ALLOW, PANS_DENY };

// ---- lifetime (UI thread) ----

// New session in a project (creates its JSONL file). Null on failure.
AgentSession* sess_create(const char* project_id, const SessionSettings* s);
// Opens a saved session (loads the transcript). Null when missing / unreadable.
AgentSession* sess_open(const char* project_id, const char* session_id);
// Stops a running turn (joins the worker) and frees everything.
void sess_close(AgentSession* s);
// Moves a session that isn't open to another project (same id). Its next turn starts from the new folder: a fresh
// system prompt, a new harness session (with a recap). False when it can't (missing, id taken there, same project).
bool sess_move(const char* from_project, const char* to_project, const char* session_id);

// ---- reading (UI thread; pointers valid until sess_unlock_read) ----

void sess_lock_read(AgentSession* s);
void sess_unlock_read(AgentSession* s);
const SessionHeader* sess_header(const AgentSession* s);
const Transcript* sess_transcript(const AgentSession* s);
const StreamAccum* sess_live(const AgentSession* s);       // the message being streamed, or null
const TodoList* sess_todos(const AgentSession* s);
const SessStatus* sess_status(const AgentSession* s);
const PermissionAsk* sess_permission(const AgentSession* s);   // null unless SS_PERMISSION
const QuestionAsk* sess_question(const AgentSession* s);       // null unless SS_QUESTION
SessionSettings sess_settings(const AgentSession* s);
// Random 32-hex-digit token naming this open session to the ade MCP tools (mcp/server.h McpCallCtx): the agent loop
// sets it around its MCP calls, harness agents pass it through `--mcp-caller`. New on every open; any thread.
const char* sess_token(const AgentSession* s);
// A turn (or queued item) is running or waiting to run. Takes the lock briefly: not while holding the read lock.
bool sess_busy(AgentSession* s);
// A user message or compaction waiting for the running turn to end (sess_queued). Pointers valid under the lock.
struct QueuedMsg {
    u32 id;                         // for sess_unqueue / sess_send_now
    bool compact;                   // a /compact request (text = its focus)
    const char* text;
    u32 att_count;
};
// The i-th waiting item, oldest first. False past the end. Under sess_lock_read.
bool sess_queued(const AgentSession* s, u32 i, QueuedMsg* out);

// ---- actions (UI thread) ----

// Sends a user message: starts a turn, or queues it when a turn is running (delivered when it ends). False when
// the text is empty and there are no attachments, or the account has no secret. The first one titles an untitled
// session at once (agent/title.h).
bool sess_send(AgentSession* s, const char* text, const Attachment* att, u32 att_count, const TurnContext* ctx);
// Stops the running turn: cancels the request / tools, commits what streamed so far (partial), ends the turn.
// Drops the queued messages too.
void sess_stop(AgentSession* s);
// Drops one queued item (sess_queued id). False when it already started or is gone.
bool sess_unqueue(AgentSession* s, u32 id);
// Runs a queued item now: moves it to the front of the queue and stops the running turn like sess_stop, keeping
// the rest of the queue (it runs after). False when it already started or is gone.
bool sess_send_now(AgentSession* s, u32 id);
void sess_answer_permission(AgentSession* s, u8 answer, const char* deny_message);
void sess_answer_question(AgentSession* s, const char* answer);
// ---- ask_user of a harness agent (the ade MCP server's ask_user; any thread, takes the lock briefly) ----
// The question shows like the native ask_user's (SS_QUESTION: sess_question, answered by sess_answer_question) and
// stays pending across tool calls while the agent's turn runs, so an MCP client's tool timeout doesn't lose it:
// asking the same question text again resumes it. One per session: a different question replaces it. Withdrawn
// when the turn is stopped or ends. Shown only while the turn is streaming / running tools (a permission prompt on
// screen first closes).
enum SessAskResult : u8 {
    SASK_PENDING,                   // on screen (or waiting for a prompt to close): poll again
    SASK_ANSWERED,                  // `answer` filled; the question is gone
    SASK_STOPPED,                   // the turn was stopped / ended: withdrawn
    SASK_REPLACED,                  // another question took its place
    SASK_NO_TURN,                   // sess_ask_begin: no turn is running
    SASK_NATIVE,                    // sess_ask_begin: not a harness turn (the native loop has its own ask_user)
};
// Shows `q`, or resumes the pending question with the same text (*resumed). SASK_PENDING with *id for sess_ask_poll,
// else SASK_NO_TURN / SASK_NATIVE.
u8 sess_ask_begin(AgentSession* s, const QuestionAsk* q, u32* id, bool* resumed);
// State of question `id`: SASK_PENDING, SASK_ANSWERED (appends the answer to `answer`), SASK_STOPPED, SASK_REPLACED.
u8 sess_ask_poll(AgentSession* s, u32 id, Vec<char>* answer);
// Account / model / effort / mode for the next request. Switching provider adds a notice to the transcript.
void sess_set_settings(AgentSession* s, const SessionSettings* st);
void sess_set_title(AgentSession* s, const char* title);
// Pinned / archived (SessionFlag bits): kept in memory so later header rewrites keep them, and written to the file.
void sess_set_flags(AgentSession* s, u8 flags);
// The user is doing something in the chat (typing in its composer): counts as activity for sess_release_agent.
// Any thread, any lock.
void sess_touch(AgentSession* s);
// Harness sessions: ends the agent process when nothing happened on either side for `idle_ms` (sends, the agent's
// own updates, typing) and no turn runs or waits. The worker keeps an agent that still runs shells in the
// background or can't load sessions (asked again 5 minutes later). The next turn starts the agent again and loads its ACP session, as
// after a restart. True when the release was queued.
bool sess_release_agent(AgentSession* s, u32 idle_ms);
// Rewind: restores files changed after message `keep` (checkpoints) and keeps the first `keep` messages. Idle only.
bool sess_rewind(AgentSession* s, u32 keep, Vec<char>* report);
// The files sess_rewind(keep) would restore or delete: NUL-separated absolute paths (exactly cp_rewind's set).
// Returns the count. Doesn't take the read lock (may be called while holding it); meant for idle sessions.
u32 sess_rewind_preview(AgentSession* s, u32 keep, Vec<char>* files);
// After a turn ended with SS_ERROR: runs the failed turn's requests again without a new user message (the failed
// partial response and its synthetic tool results are dropped, the transcript repaired). `ctx` as for sess_send
// (the account may have been fixed meanwhile). False when not idle-after-error or there is nothing to retry.
bool sess_retry(AgentSession* s, const TurnContext* ctx);
// Summarizes the conversation so far with the session's account / model and continues from a transcript that
// starts with the summary (DESIGN §6 compaction; also automatic at ~85 % of the model's context). `focus` (may be
// null / "") tells the summary what to keep in particular. Queued like a message while a turn runs. False when idle
// and there is nothing to compact (fewer than 2 messages) or the account can't be used.
bool sess_compact(AgentSession* s, const char* focus, const TurnContext* ctx);
// Transcript of the subagent the `task` tool call `call_id` ran (kept in memory for this run of the app), or null
// (unknown / still running). Valid under sess_lock_read.
const Transcript* sess_subagent(const AgentSession* s, const char* call_id);

// ---- subagents (`task` tool calls) ----
// Running ones live as long as their call; finished ones are kept in memory for this run of the app.

enum SubagentState : u8 { SUB_RUNNING, SUB_DONE, SUB_FAILED, SUB_STOPPED };
struct SubagentInfo {
    char call_id[128];              // the task call that started it (names it to sess_subagent_lock)
    char desc[128];                 // the call's short description
    u8 state;                       // SubagentState
    u8 sess_state;                  // running: its SessState (streaming / tools / retry wait)
    u64 start_ms, end_ms;           // unix ms (end 0 while running)
    u32 msgs;                       // messages in its transcript so far
};
// Running subagents first (oldest first), then finished ones (newest first). Under sess_lock_read.
u32 sess_subagents(const AgentSession* s, SubagentInfo* out, u32 cap);

struct SubagentView {
    const Transcript* tr;
    const StreamAccum* live;        // the message being streamed, or null
    bool running;
    u8 sess_state;                  // running: its SessState
    AgentSession* locked;           // the running subagent read-locked for this view (sess_subagent_unlock)
};
// Read-locks subagent `call_id` for drawing its transcript: a running one under its own lock (taken here), a finished
// one's transcript is the parent's. Call under the parent's sess_lock_read and sess_subagent_unlock before releasing
// it. False when unknown (the view is then empty and needs no unlock).
bool sess_subagent_lock(AgentSession* s, const char* call_id, SubagentView* out);
void sess_subagent_unlock(SubagentView* v);

// ---- background shells (agent/bgjobs.h) ----
// The session's background shells (`shell` with run_in_background). These take only the job table's lock, so the
// UI may call them while holding sess_lock_read. A job that exits on its own is reported to the agent (after the
// next tool results, or in a turn of its own when the session is idle); one stopped here is reported at the agent's
// next turn but starts none.
u32 sess_bg_list(AgentSession* s, BgJobInfo* out, u32 cap, u32* gen);
bool sess_bg_detail(AgentSession* s, u32 id, BgJobInfo* info, Vec<char>* command, Vec<char>* cwd, Vec<char>* output);
bool sess_bg_stop(AgentSession* s, u32 id);
// How many run now: the session's own shells and those the harness agent reported.
u32 sess_bg_running(AgentSession* s);
// Stops every running shell of the session's own (harness-owned tasks end with the agent: sess_close). Returns the count.
u32 sess_bg_stop_all(AgentSession* s);

// ---- pull requests the agent opened (agent/prwatch.h) ----
// Their CI is watched while the session is open; when the checks finish the agent is told in a turn (asks to merge,
// or to fix: PRFIX_AUTO fixes without asking). These take only the watch table's lock (fine under sess_lock_read).
u32 sess_pr_list(AgentSession* s, PrWatch* out, u32 cap, u32* gen);
// Watches a pull request the user named (/watch or /fix): `ref` from prwatch_parse_target (a number-only ref is
// resolved by gh in ctx->root's git remote). `ctx` is kept for the report turn when the session has run no turn since
// it was opened. False when it is watched already or the table is full. Works whatever TurnContext.watch_ci says.
bool sess_pr_watch(AgentSession* s, const PrRef* ref, const TurnContext* ctx);
// Sends a /review turn for `ref` (prwatch_review_prompt) and starts watching its CI right after that turn finishes
// (unless cancelled or failed), regardless of TurnContext.watch_ci.
bool sess_pr_review(AgentSession* s, const PrRef* ref, const char* focus, const TurnContext* ctx);
bool sess_pr_set_fix(AgentSession* s, u32 id, u8 fix);
bool sess_pr_remove(AgentSession* s, u32 id);

// ---- Changes panel (UI thread) ----

// Files this session changed (NUL-separated absolute paths) and a file's content before the session touched it.
u32 sess_changed_files(AgentSession* s, Vec<char>* out);
bool sess_original(AgentSession* s, const char* path, Vec<char>* out, bool* existed);
