#pragma once
// Default-login harness accounts and the vendors' own login status (DESIGN.md §1, §4).
//
// Auto-add: every harness whose vendor CLI is installed (claude / codex / agy, found by harness_detect) gets one
// account flagged AF_VENDOR_LOGIN, labelled "Claude Code" / "Codex" / "Antigravity". Such an account has no config
// folder and no environment override, so the CLI runs with its default login exactly as in the user's terminal; the
// app never copies, reads or moves that login. Rules:
//   - one AF_VENDOR_LOGIN account per harness; an existing one is kept as it is;
//   - Antigravity has one account at all: an existing (manually added) one is marked AF_VENDOR_LOGIN instead;
//   - AcctTable.auto_added remembers per harness that the account was added once, so a start never brings back an
//     account the user removed; an explicit scan (`scan`) adds it again.
// Login status: the vendor's own status command, run in the background with the account's environment
// (`claude auth status --json`, `codex login status`); Antigravity has no documented status command → unknown.
#include "acct/accounts.h"

// Chip colors of auto-added accounts (0xAABBGGRR).
u32 harness_auto_color(u8 harness);

enum HarnessAutoResult : u8 {
    HAUTO_NONE,             // vendor CLI not installed
    HAUTO_HAVE,             // the vendor-login account exists already
    HAUTO_SKIPPED,          // added once before and removed by the user (start-up only)
    HAUTO_ADDED,
    HAUTO_ADOPTED,          // Antigravity: the existing account became the vendor-login one
    HAUTO_FAILED,
};

// installed: bit (1 << Harness) per vendor CLI found. scan: an explicit user request (ignores the auto_added
// memory). out[HARNESS_COUNT] gets a HarnessAutoResult per harness (may be null). True when the table changed.
bool harness_auto_apply(AcctTable* t, u8 installed, bool scan, u8* out);
// Installed vendor CLIs from the cached detection, without blocking (starts the background scan; `wake` when it
// lands). False while the scan runs.
bool harness_auto_installed(u8* installed, void (*wake)());

// ---- login status ----
enum HarnessLoginState : u8 { HLOGIN_UNKNOWN, HLOGIN_CHECKING, HLOGIN_SIGNED_IN, HLOGIN_SIGNED_OUT };
struct HarnessLogin {
    u8 state;               // HarnessLoginState
    char who[128];          // account e-mail when the vendor reports one
    char method[96];        // "claude.ai · max", "ChatGPT", "API key" ("" unknown)
    char detail[200];       // why the state is unknown (first line of the output, timeout, not installed)
    u64 checked_ms;         // when the last check finished (0 = never)
};

// Pure: the status command's output (stdout + stderr) and exit code → state.
void harness_login_parse(u8 harness, const char* text, u32 len, i32 exit_code, HarnessLogin* out);
// Blocking check (≤ 20 s): runs the vendor's status command with the account's environment. Workers / tests only.
void harness_login_check(const Account* a, HarnessLogin* out);
// Cached status of an account (UI thread). Starts a background check when none ran yet or the last one finished
// more than max_age_ms ago (0 = only when never checked); `wake` is called when it lands. While a check runs,
// out keeps the previous result with state HLOGIN_CHECKING when there was none.
void harness_login_get(const Account* a, u32 max_age_ms, HarnessLogin* out, void (*wake)());
// Forgets the cached status (next get checks again).
void harness_login_forget(u32 account_id);
