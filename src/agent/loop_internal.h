#pragma once
// Internals of the native agent loop (agent/session.h), shared by session*.cpp, loop*.cpp, turn.cpp and the
// ask_user tool. Not for the UI.
//
// Threads: the UI thread calls sess_*; one worker thread per running session (loop_worker) runs turns until the
// queue is empty; HTTP handlers run on WinHTTP / pool threads (only between http_start and on_done); shell output
// arrives on proc reader threads; read-only tool batches run on up to 4 short-lived threads; `task` calls run
// subagents (ephemeral child sessions, subagent.cpp) on up to TASK_PAR_MAX threads, each the only writer of its
// own transcript. A child takes its parent's `lock` only briefly (usage, status output, mode, prompts),
// never while holding its own.
//
// Locks:
// - `lock` (SRW) guards everything the UI reads: header, transcript, live accum, status, todos, asks, settings,
//   queue. The worker is the only writer of the transcript, so it reads it without the lock and writes it under
//   the exclusive lock. Never call sess_* that take the lock while holding sess_lock_read.
// - `cp_lock` (SRW) guards the checkpoints: writing tools (exclusive) vs the Changes panel (shared).
// - `call_cs` guards the in-flight HttpCall so sess_stop can cancel it.
// - `io_cs` serializes writes to the session file (session_append on the worker vs set_title on the UI).
#include "agent/checkpoint.h"
#include "agent/prwatch.h"
#include "agent/session.h"
#include "llm/provider.h"
#include "mcp/hub.h"
#include <atomic>
#include <windows.h>

struct HttpCall;
struct TitleJob;

// Deep copy of a TurnContext (turn.cpp).
struct TurnCopy {
    Account account;
    char* root;
    char** extra_roots;
    u32 extra_root_count;
    PermRule* rules;
    u32 rule_count;
    char* global_instructions;
    char* project_instructions;
    bool read_agents_md, read_claude_md, read_gemini_md;
    char* bash_path;
    char* bin_dir;
    char* preamble_override;
    bool web_search;
    bool use_worktrees;
    bool watch_ci;
    bool hide_browser;
    bool hide_peregrine;
};

struct PendingAtt {
    char* mime;
    char* data_b64;
    char* text;
    char* name;
};

// What a queued item asks the worker to do.
enum PendingKind : u8 {
    PM_SEND,                        // a user message (sess_send)
    PM_RETRY,                       // re-run the failed turn's requests (sess_retry)
    PM_COMPACT,                     // summarize the conversation (sess_compact; text = focus)
    PM_SETTINGS,                    // apply changed settings to the idle harness agent (no turn, no ctx)
    PM_NOTIFY,                      // background shells ended / a pull request's CI finished: tell the agent in a turn
                                    // of its own (no ctx: the last turn's is reused; nothing happens when the agent
                                    // already knows)
    PM_RELEASE,                     // end the idle harness agent (sess_release_agent; no turn, no ctx)
};

// A user message waiting for the worker (sess_send), or a retry / compaction request.
struct PendingMsg {
    TurnCopy ctx;
    char* text;
    PendingAtt* atts;
    u32 att_count;
    u8 kind;                        // PendingKind (pending_make leaves PM_SEND)
    u32 id;                         // set by enqueue: names the item to sess_unqueue / sess_send_now
    PrRef watch_after;              // sess_pr_review: watch this pull request's CI once the turn finishes (number != 0)
};

constexpr u32 TASK_PAR_MAX = 4;    // subagents of one tool batch running at once

// A subagent run: finished native `task` runs, plus live/finished harness subagents (RFD or tool-call detected).
// Guarded by the parent session's `lock`.
struct SubRun {
    char call_id[128];
    char desc[128];
    u8 state;                       // SubagentState (SUB_RUNNING while a harness subagent runs)
    u8 sess_state;                  // running: its SessState (SS_STREAMING / SS_TOOLS / SS_PERMISSION)
    u64 start_ms, end_ms;
    Transcript tr;
    StreamAccum* live;              // non-null while a live harness subagent is streaming
    bool rfd;                       // true: ACP RFD subagent_update (persists across turns until idle)
    bool async_launch;              // true: tool returned immediately while worker keeps running
    char agent_id[128];             // optional secondary id (swarm worker name / conversationId / agentId)
    void* ctx;                      // backend-owned stream state (freed via free_ctx)
    void (*free_ctx)(void*);
};

constexpr u32 EXT_BGJOB_MAX = 16;
constexpr u32 EXT_BGJOB_ID_BASE = 10000;

// Background shell task owned by a harness (Claude Code Bash run_in_background, Antigravity run_command).
// Guarded by ExtBgJobs.lock (lock order: s->lock -> ext_jobs.lock, same as s->jobs).
struct ExtBgJob {
    u32 id;                         // 0 = free; >= EXT_BGJOB_ID_BASE + 1
    u8 state;                       // BgJobState
    i32 exit_code;
    u64 start_ms, end_ms;
    char call_id[128];
    char ext_id[128];
    char description[BGJOB_DESC_CAP];
    char command[512];
    char cwd[PATH_CAP];
    char log_path[PATH_CAP];
    Vec<char> fallback_out;
};

struct ExtBgJobs {
    SRWLOCK lock;
    ExtBgJob jobs[EXT_BGJOB_MAX];
    u32 next_id;
    u32 gen;
};

// ask_user of a harness agent through the ade MCP server (sess_ask_*, loop_ask.cpp; under lock). It outlives the
// tool call that asked it (MCP clients time out long calls), and belongs to the turn it was asked in.
struct ExtAsk {
    QuestionAsk q;
    u32 id;                         // 0 = none
    u32 seq;                        // last id handed out
    u32 turn;                       // status.turn it was asked in: stale once that turn is over
    u8 prev;                        // state SS_QUESTION replaced (restored when answered / withdrawn)
    bool shown;                     // in s->question with SS_QUESTION set (a permission prompt may cover it a while)
    bool answered;                  // `answer` waits for the agent to collect it
    Vec<char> answer;
};

struct AgentSession {
    SRWLOCK lock;
    SessionHeader header;
    Transcript tr;
    StreamAccum* live;              // heap; shown by sess_live while live_active
    bool live_active;
    SessStatus status;
    TodoList todos;
    PermissionAsk perm;
    QuestionAsk question;
    SessionSettings settings;
    bool header_dirty;              // settings changed since the file's header was written

    // worker
    HANDLE thread;
    bool running;                   // a worker owns the session (under lock)
    bool closing;                   // sess_close started: background job events start nothing (under lock)
    Vec<PendingMsg*> queue;         // under lock
    u32 queue_seq;                  // last PendingMsg id handed out (under lock)
    bool worker_starting;           // a new worker hasn't taken queue[0] yet: it isn't waiting (under lock)
    TurnCopy cur;                   // context of the running turn (worker)
    bool have_cur;
    volatile bool cancel;           // sess_stop; cleared when a turn starts
    HANDLE cancel_ev;               // manual reset, set by sess_stop
    HANDLE answer_ev;               // auto reset, set by sess_answer_*
    CRITICAL_SECTION call_cs;
    HttpCall* call;
    CRITICAL_SECTION io_cs;
    SRWLOCK cp_lock;
    Checkpoints cp;
    bool cp_ok;
    BgJobs jobs;
    ExtBgJobs ext_jobs;             // harness-owned background tasks (merged into sess_bg_list / sess_bg_detail)
    PrWatches prs;                  // pull requests the agent opened, their CI (agent/prwatch.h)
    TurnCopy notify_ctx;            // sess_pr_watch: the context a report turn uses when no turn ran yet (under lock)
    bool have_notify_ctx;
    u8 perm_answer;                 // PermAnswer (under lock)
    bool mode_changed;              // the user switched the mode during a running turn (under lock; harness)
    char deny_msg[512];
    bool answered;
    Vec<char> answer_text;          // ask_user answer (under lock)
    ExtAsk xask;                    // a harness agent's ask_user (under lock)

    // system prompt, frozen at the first send (persisted beside the checkpoints)
    Vec<char> sys_cached, sys_rest, sys_dynamic; // NUL-terminated
    Vec<char> seen_rest;            // harness sessions: instructions the running agent has (native ones read the
                                    // transcript's last note instead: survives reopen, retry and compaction)
    bool prompt_ready;

    void* harness;                  // agent/harness*: the ACP connection of a harness session (owned there)
    // sess_release_agent: last activity on either side (GetTickCount64 ms; any thread: loop_touch), and when the UI
    // may ask again after the agent was kept for its background shells (UI thread)
    std::atomic<u64> active_ms;
    u64 release_retry_ms;

    std::atomic<i64> last_wake_us;
    std::atomic<bool> wake_pending;
    u64 rng;
    char token[33];                 // sess_token: 128-bit random hex, names this session to the ade MCP tools

    // MCP tools: one hub snapshot per session, taken at its first native turn (stable tool list for prompt
    // caching; servers added later join new sessions only). Released by loop_session_free; subagents borrow it.
    McpToolSnapshot* mcp;

    u8 req_effort;                  // Effort the current request was sent with (recorded on its message; worker)

    // compaction
    bool compact_due;               // the last response passed the threshold: compact before the next turn (worker)

    // read-only roots: the turn's extra roots + the discovered skill folders (read / glob / grep / list may read
    // them without asking; writes keep the normal rules). Rebuilt at every turn start (worker).
    Vec<char> ro_buf;               // NUL-separated paths
    Vec<const char*> ro_roots;      // into ro_buf

    // subagents (task tool). A subagent is an ephemeral AgentSession whose `parent` is the session that started
    // it: it is never persisted, writes go to the parent's checkpoints, permission prompts / questions surface in
    // the parent (one at a time, ask_cs), and sess_stop of the parent stops it.
    AgentSession* parent;
    bool ephemeral;                 // no session file / title / prompt file
    const char* replay_sub;         // replay transport: subfolder of the replay dir ("task") or null
    char task_desc[128];            // subagent: the task's short description (status line)
    char task_call[128];            // subagent: id of the task call that started it
    u64 task_start_ms;              // subagent: when it started (unix ms)
    CRITICAL_SECTION ask_cs;        // parent: serializes the subagents' prompts
    AgentSession* children[TASK_PAR_MAX];   // running subagents (under lock)
    u32 child_count;
    Vec<SubRun*> subruns;           // finished subagent transcripts (under lock)

    // title (title.cpp): the background job naming the session after its first prompt (UI thread)
    TitleJob* title_job;
    bool title_tried;
    bool title_auto;                // header.title was set automatically from the first prompt
};

// ---- session.cpp ----
// Queue items the UI lists as waiting (sends, compactions): SessStatus.queued (under lock).
u32 loop_queued_msgs(const AgentSession* s);
AgentSession* loop_session_alloc();
void loop_session_free(AgentSession* s);        // also for subagents (doesn't join a worker)
inline AgentSession* loop_root(AgentSession* s) { return s->parent ? s->parent : s; }
// Something happened in the session (user or agent): its idle agent isn't released before IDLE time passes again.
inline void loop_touch(AgentSession* s) { loop_root(s)->active_ms.store(GetTickCount64()); }
void loop_wake(AgentSession* s, bool force);    // coalesced to <= 60 Hz unless force
void loop_wake_flush(AgentSession* s);          // delivers a coalesced wake that is still pending
void loop_set_state(AgentSession* s, u8 state);
// Appends message `m` to the session file (worker; io_cs).
void loop_persist(AgentSession* s, u32 m);
// Rewrites the whole session file (header + every message).
void loop_persist_all(AgentSession* s);
// Ends the turn with SS_ERROR and `msg`.
void loop_fail(AgentSession* s, const char* msg);
// Sets the title from the first user message when it is still empty.
void loop_auto_title(AgentSession* s);
// Todo list from the last todo_write call of the transcript (open / rewind).
void loop_rebuild_todos(AgentSession* s);

// ---- loop.cpp ----
DWORD WINAPI loop_worker(void* session);
// Requests → tools → requests ... until the model stops (the turn's body; subagents run it on their own session).
void loop_run_requests(AgentSession* s);
// The model / effort for the next request: session setting, else the account default, else the provider's first.
void loop_pick_model(AgentSession* s, char* out, u32 cap, u8* effort);
struct ReqResult;
// One request for transcript `t` (model, effort, system, tools in `o`; the rest is filled here) with retries:
// authorizes the account (or picks the replay transport, `replay_sub` = subfolder), builds and sends it. The
// response is in `accum` (null = the session's live accum). rr->outcome RO_ERROR when it couldn't even be built.
void loop_exchange(AgentSession* s, const Transcript* t, RequestOpts* o, StreamAccum* accum, const char* replay_sub, u32 replay_n,
                   ReqResult* rr);

// ---- loop_turn.cpp ----
// Adds result parts for every non-server tool call of the last message that has none yet ("interrupted" etc.).
void loop_close_calls(AgentSession* s, const char* text);
// Before a new user message: a trailing assistant message with unanswered tool calls gets error results.
void loop_repair(AgentSession* s);
// Retry: number of messages to keep so the failed response (assistant message with STOP_ERROR / STOP_CANCELLED and
// its synthetic results) is dropped. *ok = false when the kept transcript wouldn't end with a user message.
u32 loop_retry_keep(const Transcript* t, bool* ok);
// Checkpoint turn base: user messages among the first `count`, counting the ones a compaction summarized
// (monotonic across compactions). The checkpoint turn of message `count` is this + 1.
u32 loop_turn_of(const Transcript* t, u32 count);

// ---- loop_stream.cpp ----
enum ReqOutcome : u8 { RO_OK, RO_RETRY, RO_ERROR, RO_CANCELLED };
struct ReqSpec {
    const ProviderAdapter* ad;
    const char* url;
    const char* headers;
    const char* body;
    u32 body_len;
    const char* replay_dir;         // non-null: replay transport instead of HTTP
    u32 replay_n;                   // request number for replay files
    StreamAccum* accum;             // where the response goes; null = s->live (shown to the UI)
};
struct ReqResult {
    u8 outcome;                     // ReqOutcome
    char error[1024];
    f64 retry_after;                // seconds from Retry-After / retry-after-ms (0 = none)
    u32 http_status;                // last attempt's HTTP status (0 = none / replay)
};
// One request: streams into rq->accum / s->live (reset first). The accum stays filled for the caller to commit.
// Rate-limit headers go to the session status (the parent's for a subagent) and the per-account table.
void loop_request(AgentSession* s, const ReqSpec* rq, ReqResult* out);
void loop_live_reset(AgentSession* s);

// ---- loop.cpp: background shells ----
// Adds the report of background shells that ended unseen (bgjobs_take_report) to message m as a PF_APP_NOTE text
// part. Top-level sessions only; under the exclusive lock. True when one was added.
bool loop_add_bg_report(AgentSession* s, u32 m, const Vec<char>* report);
// After a turn: pull requests its tool calls created are watched (TurnCopy.watch_ci), an explicit post-turn watch
// (sess_pr_review) starts unless the turn failed or was stopped, and a git push wakes paused watches. `from` = the
// transcript's message count when the turn started. Top-level sessions only (worker).
void loop_watch_prs(AgentSession* s, u32 from, const PrRef* watch_after = nullptr);

// ---- loop_tools.cpp ----
// Runs the tool calls of message `msg` and commits one results message. False when the turn was cancelled.
// *cut = some calls were cut off by the output limit.
bool loop_run_tools(AgentSession* s, u32 msg, bool* cut);
// Rebuilds s->ro_roots from the turn's extra roots and the skill folders found for its roots (worker).
void loop_scan_ro_roots(AgentSession* s);
// Appends text to the running tool's output tail (status line), on the root session.
void loop_tool_output(AgentSession* s, const char* bytes, u32 len);

// ---- compact_run.cpp ----
// Summarizes the transcript and replaces it with the summary message (see compact.h). `mid_turn`: the loop
// continues right after (the summary asks the model to go on). False (transcript unchanged) on failure / stop;
// `err` gets the reason.
bool loop_compact(AgentSession* s, const char* focus, bool mid_turn, char* err, u32 cap);
// True when the committed response `m` used more than the threshold of its model's context.
bool loop_over_threshold(const AgentSession* s, u32 m);

// ---- subagent.cpp ----
// Runs one `task` call (arguments JSON) as a subagent of `s` and fills the tool result.
void subagent_run(AgentSession* s, const char* call_id, const char* args, u32 args_len, ToolResult* out);

// ---- title.cpp (UI thread) ----
// First send of an untitled session: sets the provisional title (first line of `text`, else the first attachment's
// name) and, when ctx->ai_title, starts the job asking a fast model for a better one. Once per session.
void title_start(AgentSession* s, const char* text, const Attachment* att, u32 att_count, const TurnContext* ctx);
// Stops a running title job and joins it (sess_close).
void title_stop(AgentSession* s);

// ---- loop_ask.cpp ----
// Shows a question (SS_QUESTION) and waits for sess_answer_question. False when stopped.
bool loop_ask_question(AgentSession* s, const QuestionAsk* q, Vec<char>* answer);
// Shows a permission prompt (SS_PERMISSION) and waits. Returns the PermAnswer (PANS_DENY when stopped);
// `deny_msg` gets the user's message for a deny.
u8 loop_ask_permission(AgentSession* s, const PermissionAsk* a, char* deny_msg, u32 cap);
bool loop_wait_cancel(AgentSession* s, u32 ms);    // true when stopped during the wait
// A harness agent's ask_user (s->xask), under the exclusive lock. Withdraw: the turn is being stopped (hides it).
void loop_xask_withdraw(AgentSession* s);
// Takes the user's answer when the question on screen is the pending s->xask. False: it isn't (native question).
bool loop_xask_answer(AgentSession* s, const char* answer, u32 len);

// ---- turn.cpp ----
bool turn_copy(TurnCopy* out, const TurnContext* in);
void turn_free(TurnCopy* t);
PendingMsg* pending_make(const char* text, const Attachment* att, u32 n, const TurnContext* ctx);
void pending_free(PendingMsg* p);
// Appends the user message (instructions note as a PF_APP_NOTE part, text, attachments) to the transcript; returns
// its index (~0u on failure).
u32 turn_add_user_msg(Transcript* t, const PendingMsg* p, const char* note, u32 note_len);
// Number of ROLE_USER messages among the first `count`: the checkpoint turn of message `count` is that + 1.
u32 turn_user_count(const Transcript* t, u32 count);

// ---- loop_prompt.cpp ----
// What the agent knows of the instructions, which decides whether they changed for it.
enum InstrBase : u8 {
    IB_TRANSCRIPT,          // native: the frozen system prompt, then the transcript's last instructions note
    IB_RUNNING_AGENT,       // harness agent already running: what it started with / was last told (seen_rest)
    IB_NEW_AGENT,           // harness agent starting this turn: it gets the current ones anyway (no note)
};
// Builds the system prompt on the first turn (or loads the saved one) and fills `note` when instructions changed.
void loop_prompt_prepare(AgentSession* s, const TurnCopy* ctx, u8 base, Vec<char>* note);
// Flags the instructions notes of older session files (plain text then) as PF_APP_NOTE.
void loop_flag_old_notes(Transcript* t);
