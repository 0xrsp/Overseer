#pragma once
// Internals of the native agent loop (agent/session.h), shared by session*.cpp, loop*.cpp, turn.cpp and the
// ask_user tool. Not for the UI.
//
// Threads: the UI thread calls sess_*; one worker thread per running session (loop_worker) runs turns until the
// queue is empty; HTTP handlers run on WinHTTP / pool threads (only between http_start and on_done); shell output
// arrives on proc reader threads; read-only tool batches run on up to 4 short-lived threads.
//
// Locks:
// - `lock` (SRW) guards everything the UI reads: header, transcript, live accum, status, todos, asks, settings,
//   queue. The worker is the only writer of the transcript, so it reads it without the lock and writes it under
//   the exclusive lock. Never call sess_* that take the lock while holding sess_lock_read.
// - `cp_lock` (SRW) guards the checkpoints: writing tools (exclusive) vs the Changes panel (shared).
// - `call_cs` guards the in-flight HttpCall so sess_stop can cancel it.
// - `io_cs` serializes writes to the session file (session_append on the worker vs set_title on the UI).
#include "agent/checkpoint.h"
#include "agent/session.h"
#include "llm/provider.h"
#include <atomic>
#include <windows.h>

struct HttpCall;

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
};

struct PendingAtt {
    char* mime;
    char* data_b64;
    char* text;
    char* name;
};

// A user message waiting for the worker (sess_send).
struct PendingMsg {
    TurnCopy ctx;
    char* text;
    PendingAtt* atts;
    u32 att_count;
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
    Vec<PendingMsg*> queue;         // under lock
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
    Vec<PermRule> always_rules;     // "always allow" answers of this session (worker)
    Vec<char> new_rules;            // NUL-separated rule texts for sess_take_new_rule (under lock)
    u8 perm_answer;                 // PermAnswer (under lock)
    char deny_msg[512];
    bool answered;
    Vec<char> answer_text;          // ask_user answer (under lock)

    // system prompt, frozen at the first send (persisted beside the checkpoints)
    Vec<char> sys_cached, sys_rest; // NUL-terminated
    Vec<char> seen_rest;            // instructions as of the last note / build
    bool prompt_ready;

    void* harness;                  // agent/harness*: the ACP connection of a harness session (owned there)

    std::atomic<i64> last_wake_us;
    std::atomic<bool> wake_pending;
    u64 rng;
};

// ---- session.cpp ----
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

// ---- loop_turn.cpp ----
// Adds result parts for every non-server tool call of the last message that has none yet ("interrupted" etc.).
void loop_close_calls(AgentSession* s, const char* text);
// Before a new user message: a trailing assistant message with unanswered tool calls gets error results.
void loop_repair(AgentSession* s);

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
};
struct ReqResult {
    u8 outcome;                     // ReqOutcome
    char error[1024];
    f64 retry_after;                // seconds from Retry-After / retry-after-ms (0 = none)
};
// One request: streams into s->live (reset first). The accum stays filled for the caller to commit.
void loop_request(AgentSession* s, const ReqSpec* rq, ReqResult* out);
void loop_live_reset(AgentSession* s);

// ---- loop_tools.cpp ----
// Runs the tool calls of message `msg` and commits one results message. False when the turn was cancelled.
// *cut = some calls were cut off by the output limit.
bool loop_run_tools(AgentSession* s, u32 msg, bool* cut);

// ---- loop_ask.cpp ----
// Shows a question (SS_QUESTION) and waits for sess_answer_question. False when stopped.
bool loop_ask_question(AgentSession* s, const QuestionAsk* q, Vec<char>* answer);
// Shows a permission prompt (SS_PERMISSION) and waits. Returns the PermAnswer (PANS_DENY when stopped);
// `deny_msg` gets the user's message for a deny.
u8 loop_ask_permission(AgentSession* s, const PermissionAsk* a, char* deny_msg, u32 cap);
bool loop_wait_cancel(AgentSession* s, u32 ms);    // true when stopped during the wait

// ---- turn.cpp ----
bool turn_copy(TurnCopy* out, const TurnContext* in);
void turn_free(TurnCopy* t);
PendingMsg* pending_make(const char* text, const Attachment* att, u32 n, const TurnContext* ctx);
void pending_free(PendingMsg* p);
// Appends the user message (note, text, attachments) to the transcript; returns its index (~0u on failure).
u32 turn_add_user_msg(Transcript* t, const PendingMsg* p, const char* note, u32 note_len);
// Number of ROLE_USER messages among the first `count`: the checkpoint turn of message `count` is that + 1.
u32 turn_user_count(const Transcript* t, u32 count);

// ---- loop_prompt.cpp ----
// Builds the system prompt on the first turn (or loads the saved one) and fills `note` when instructions changed.
void loop_prompt_prepare(AgentSession* s, const TurnCopy* ctx, Vec<char>* note);
