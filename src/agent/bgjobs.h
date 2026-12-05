#pragma once
// Background shells (shell run_in_background, agent/tools_shell.cpp): one table per session, shared by the worker
// (the shell tools), the UI (list, output, stop) and the thread pool (a wait on each job's process). Everything in
// the table is guarded by its lock; the Proc of a slot is only spawned / closed by the worker while the slot is
// invisible (id 0) or ended.
//
// The agent is told when a job ends, so it never has to poll: a job that exits fires on_event(BGE_EXIT) (the
// session starts a turn when it is idle), and bgjobs_take_report collects the endings the agent hasn't seen yet as
// one text (added after the next tool results or to the next user message). A job the user stops fires
// BGE_STOPPED: reported at the agent's next turn, but it starts none by itself.
//
// Lock order: the session lock may be held while taking this one, never the other way round (on_event is called
// with no lock held).
#include "zc/proc.h"

constexpr u32 BGJOB_MAX = 16;
constexpr u32 BGJOB_LOG_CAP = 512 * 1024;   // raw output kept per job for the UI (the oldest half is dropped)
constexpr u32 BGJOB_DESC_CAP = 160;

enum BgJobState : u8 { BGJ_RUNNING, BGJ_EXITED, BGJ_KILLED };
enum BgEvent : u8 {
    BGE_STARTED,            // a new job became visible (worker thread)
    BGE_OUTPUT,             // new output (reader thread)
    BGE_EXIT,               // a job ended on its own (thread pool)
    BGE_STOPPED,            // a job the user stopped has ended (thread pool)
};

struct BgJobs;
struct BgJob {
    Proc proc;
    BgJobs* owner;
    void* wait;             // RegisterWaitForSingleObject handle (process exit); null when none
    u32 id;                 // 0 = free slot
    u8 state;               // BgJobState
    bool by_user;           // stopped from the UI
    bool reported;          // the agent knows it ended (shell_output / shell_kill / a report)
    i32 exit_code;
    u64 start_ms, end_ms;   // unix ms; end_ms 0 while running
    char* command;          // full command (malloc)
    char description[BGJOB_DESC_CAP];   // the call's description argument ("" = none)
    char cwd[PATH_CAP];
    Vec<char> log;          // raw output for the UI: the last BGJOB_LOG_CAP bytes at most
    u64 log_total;          // bytes received in all
};

struct BgJobs {
    void* lock;             // SRWLOCK storage (zero = initialized)
    BgJob jobs[BGJOB_MAX];
    u32 next_id;
    u32 gen;                // bumped on every change the UI shows
    void (*on_event)(void* user, u8 event);     // BgEvent; any thread, no lock held; may be null
    void* user;
};

// ---- worker (the shell tools) ----

// Picks a slot for a new job (free, else an ended one the agent knows about, else the oldest ended one), closes
// what it held and returns it cleared (id 0). Null when all are running. Takes no lock while closing.
BgJob* bgjob_slot(BgJobs* jobs);
// After proc_spawn into slot->proc (with bgjob_on_output as on_out, the slot as user): makes the job visible and
// starts waiting for its exit. Returns the job id.
u32 bgjob_started(BgJob* slot, const char* command, const char* description, const char* cwd);
void bgjob_on_output(void* job, const char* bytes, u32 len);
// The running job with this id under the lock, or null. Pair with bgjobs_unlock.
BgJob* bgjobs_lock_find(BgJobs* jobs, u32 id);
void bgjobs_unlock(BgJobs* jobs);
// Marks a job ended (exit code, or killed). True when it was running. Takes the lock.
bool bgjob_mark_ended(BgJob* j, i32 code, bool killed, bool reported);
// Ends every job (kills what still runs, waits for the exit callbacks) and frees everything. No lock may be held.
void bgjobs_free(BgJobs* jobs);

// ---- reports for the agent ----

// Appends one block per ended job the agent hasn't been told about (marking them reported): how it ended, its
// command and the last lines of its output. Returns the number of jobs.
u32 bgjobs_take_report(BgJobs* jobs, Vec<char>* out);
// True when some ended job wasn't reported yet.
bool bgjobs_have_report(BgJobs* jobs);

// ---- UI ----

struct BgJobInfo {
    u32 id;
    u8 state;               // BgJobState
    bool by_user;
    bool external;          // true: harness-owned background shell (read-only: cannot be killed directly by Overseer)
    i32 exit_code;
    u64 start_ms, end_ms;
    u64 out_bytes;          // output received so far
    char description[BGJOB_DESC_CAP];
    char command[256];      // first line, cut
};
// Jobs, running first, then ended ones newest first. Returns the count; *gen (may be null) gets the table's gen.
u32 bgjobs_list(BgJobs* jobs, BgJobInfo* out, u32 cap, u32* gen);
// One job: info, the full command, the cwd and its output so far (ANSI codes / progress bar CRs applied; empty
// Vecs stay usable). False when the id is gone.
bool bgjobs_detail(BgJobs* jobs, u32 id, BgJobInfo* info, Vec<char>* command, Vec<char>* cwd, Vec<char>* output);
// Stops a running job (kills its process tree). False when it isn't running.
bool bgjobs_stop(BgJobs* jobs, u32 id);

// ---- shared ----

// Strips ANSI escapes, turns CRLF into LF and applies lone CRs (progress bars); trims trailing blank space.
void shell_clean_output(const char* s, u32 n, Vec<char>* out);
// "45 s", "2 min 13 s", "1 h 5 min".
void bg_fmt_duration(u64 ms, char* out, u32 cap);
