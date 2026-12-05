#pragma once
// Pull requests the agent opened and their CI (DESIGN.md §6 "Pull request CI"). When a turn's tool calls created a
// pull request (`gh pr create`, a GitHub MCP `create_pull_request`), the session watches it: a thread-pool timer runs
// `gh pr view <url> --json state,headRefOid,statusCheckRollup` until every check of the head commit has finished.
// Then the agent is told in a turn of its own (like a background shell that ended, agent/bgjobs.h): checks passed →
// ask the user whether to merge; failed → ask whether to fix, or with auto-fix (the user's choice per pull request,
// asked by a card above the composer) fix and push without asking, up to PR_AUTO_ROUNDS times in a row. A new head
// commit (the fix pushed) is watched again; a merged / closed pull request ends the watch.
//
// One table per session, shared by the worker (prwatch_add, take_report), the UI (list, set_fix, remove) and the
// timer callback (polls). Everything is guarded by its lock; on_event is called with no lock held.
// Lock order: the session lock may be held while taking this one, never the other way round.
//
// The parsing and the state machine are pure (prwatch_parse.cpp, tested with byte strings); prwatch.cpp runs gh.
#include "llm/transcript.h"
#include "zc/vec.h"
#include <atomic>

constexpr u32 PRWATCH_MAX = 4;          // watched pull requests per session
constexpr u32 PR_FAILED_MAX = 8;        // failed checks listed by name
constexpr u32 PR_AUTO_ROUNDS = 3;       // automatic fix rounds in a row before the agent asks again

enum PrFix : u8 {
    PRFIX_UNSET,                        // the card asks; a result arriving first counts as PRFIX_ASK
    PRFIX_ASK,                          // failed checks: the agent asks the user whether to fix them
    PRFIX_AUTO,                         // failed checks: the agent fixes and pushes without asking
};

enum PrPhase : u8 {
    PRP_WAITING,                        // no checks on the head commit yet
    PRP_RUNNING,                        // some checks still pending
    PRP_PASSED,                         // every check of the head commit finished, none failed
    PRP_FAILED,                         // every check finished, some failed
    PRP_MERGED,                         // ended: the pull request was merged
    PRP_CLOSED,                         // ended: closed without merging
    PRP_NO_CHECKS,                      // ended: no checks appeared on the head commit
    PRP_GAVE_UP,                        // ended: gh kept failing or nothing finished for hours (error says why)
};
inline bool pr_phase_ended(u8 p) { return p >= PRP_MERGED; }

enum PrState : u8 { PRS_OPEN, PRS_MERGED, PRS_CLOSED };

// A pull request named by its web URL: https://<host>/<owner>/<repo>/pull/<number>. Only `number` set (owner ""):
// named by number alone (/watch 12), the repository comes from gh in the watch's folder at the first poll.
struct PrRef {
    char host[64], owner[64], repo[100];
    u32 number;
    char url[300];                      // rebuilt from the parts (only safe characters); "" until resolved
};

struct PrCheck {
    char name[96];                      // "workflow / job" or the status context
    char url[300];                      // details page ("" = none)
};

// One answer of `gh pr view --json state,headRefOid,statusCheckRollup`.
struct PrPoll {
    char url[300];                      // the pull request's URL as gh reports it ("" = not sent)
    u8 state;                           // PrState
    char head[48];                      // head commit sha
    u32 total, pending, passed, failed;
    u32 failed_listed;                  // entries in failed_list (<= PR_FAILED_MAX)
    PrCheck failed_list[PR_FAILED_MAX];
};

struct PrWatch {
    u32 id;                             // 0 = free slot
    PrRef ref;
    bool by_user;                       // the user named it (/watch), the agent didn't open it here
    char dir[1024];                     // number-only ref: the folder whose git remote gh resolves it in
    u8 fix;                             // PrFix
    u8 phase;                           // PrPhase
    PrPoll last;                        // last good poll (head "" = none yet)
    char reported[48];                  // head commit whose result went (or is going) to the agent
    bool report_due;                    // that result waits for prwatch_take_report
    u32 auto_rounds;                    // automatic fix rounds in a row (a pass resets it)
    u32 errors;                         // gh failures in a row
    char error[200];                    // last gh failure ("" = none)
    u64 added_ms, head_ms, next_ms;     // unix ms: watch started, head commit first seen, next poll due (0 = paused:
                                        // a result was reported an hour ago; prwatch_resume wakes it)
};

// ---- pure (prwatch_parse.cpp) ----

// The first github.com pull request URL in `text` (https://github.com/<owner>/<repo>/pull/<n>). False when there is
// none (other hosts don't count: see prwatch_parse.cpp).
bool prwatch_pr_url(const char* text, u32 len, PrRef* out);
// True when a tool call (its name, and its arguments JSON or command title) creates a pull request.
bool prwatch_is_create(const char* name, const char* args);
// True when a tool call runs `git push` (a watch paused after its result looks for new checks again).
bool prwatch_is_push(const char* name, const char* args);
// Pull requests created by the tool calls of messages [from, end): the call creates one and its result (same id)
// names the URL. Returns the count (<= cap), duplicates dropped. *pushed (may be null): some call ran git push.
u32 prwatch_scan(const Transcript* t, u32 from, PrRef* out, u32 cap, bool* pushed);
// What the user typed after /watch or /fix: optional leading "pr" word, then a pull request URL, "owner/repo#12" or
// "12" / "#12" (number only). False when it is none of these.
bool prwatch_parse_target(const char* arg, PrRef* out);
// What the user typed after /review: optional leading "pr" word, a pull request target (prwatch_parse_target), and
// optional extra focus text after white space. False when no valid pull request target is found.
bool prwatch_parse_review(const char* arg, PrRef* out, char* focus, u32 focus_cap);
// Prompt instructing the agent to review `ref` and automatically fix all findings (appended to out). `focus` may be
// null or empty.
void prwatch_review_prompt(const PrRef* ref, const char* focus, Vec<char>* out);
// Parses gh's JSON answer. False when it isn't one (no state).
bool prwatch_parse_view(const char* json, u32 len, PrPoll* out);

enum PrStep : u8 { PRSTEP_CHANGED, PRSTEP_REPORT };
// Applies one poll (`p` null = gh failed with `err`) at `now` (unix ms): phase, counts, next_ms; a number-only ref
// takes the URL gh reported (a pull request outside github.com ends the watch). PRSTEP_REPORT when the head
// commit's checks have just all finished (report_due is set).
u8 prwatch_step(PrWatch* w, const PrPoll* p, const char* err, u64 now);
// The text telling the agent about a due result (appended to out); clears report_due, turns PRFIX_UNSET into
// PRFIX_ASK and counts an automatic fix round. Nothing when no result is due.
void prwatch_report(PrWatch* w, Vec<char>* out);
// "checks running · 3 of 5 done", "2 of 5 checks failed", "merged", ...: the watch's state for the UI.
void prwatch_status_text(const PrWatch* w, char* out, u32 cap);

// ---- the table (prwatch.cpp) ----

enum PrEvent : u8 {
    PRE_CHANGED,                        // something the UI shows changed (timer thread)
    PRE_REPORT,                         // a result waits for the agent (timer thread)
};

struct PrWatches {
    void* lock;                         // SRWLOCK storage (zero = initialized)
    PrWatch w[PRWATCH_MAX];
    u32 next_id;
    u32 gen;                            // bumped on every change the UI shows
    void* timer;                        // PTP_TIMER, created by the first add
    bool polling, stopping;
    std::atomic<bool> cancel;           // prwatch_free: stops a running gh
    void (*on_event)(void* user, u8 event);     // PrEvent; any thread, no lock held; may be null
    void* user;
};

// Starts watching a pull request (first poll after a few seconds). `dir`: where gh resolves a number-only ref (may
// be null otherwise); `by_user`: named by the user (/watch). False when it is watched already or the table is full
// of watches that haven't ended.
bool prwatch_add(PrWatches* ws, const PrRef* ref, const char* dir, bool by_user);
// Appends the due results (prwatch_report, one paragraph each). Returns how many.
u32 prwatch_take_report(PrWatches* ws, Vec<char>* out);
// The watches, oldest first. Returns the count; *gen (may be null) gets the table's gen.
u32 prwatch_list(PrWatches* ws, PrWatch* out, u32 cap, u32* gen);
bool prwatch_set_fix(PrWatches* ws, u32 id, u8 fix);
// The agent pushed: watches that haven't ended poll again soon (a paused one wakes up).
void prwatch_resume(PrWatches* ws);
// Stops watching (the row goes away). False when the id is gone.
bool prwatch_remove(PrWatches* ws, u32 id);
// Stops the timer (waits for a running poll, cancelling its gh) and clears the table. No lock may be held.
void prwatch_free(PrWatches* ws);
// Test hook: the gh program to run (null = "gh.exe" found the system way) and the delay before a new watch's first
// poll (0 = the default few seconds).
void prwatch_set_gh(const char* exe, u32 first_poll_ms = 0);
