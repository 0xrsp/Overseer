#pragma once
// How each harness agent is launched (DESIGN.md §1, §11), found on this machine:
//   Claude Code   claude-agent-acp(.exe) on PATH or beside `claude`, else `npx -y @agentclientprotocol/claude-agent-acp`;
//                 CLAUDE_CODE_EXECUTABLE = the user's claude.exe when it is new enough (≥ 2.1.328), else the
//                 adapter's bundled Claude Code runs.
//   Codex         codex-acp(.exe / .cmd) on PATH, else `npx -y @agentclientprotocol/codex-acp`; CODEX_PATH = codex.exe
//                 when one exists.
//   npx fallback  once the package is in npx's cache, npx updates it there (one `npx -y --package=<pkg> -- node -e 0`
//                 per scan) and `node <cached bin script>` starts the agent: no npx / cmd.exe beside every agent.
//                 `node` is the one `node -p process.execPath` names, so a version manager's shim (nvm, volta)
//                 doesn't stay alive beside every agent either.
//   Antigravity   `agy acp`.
// The vendor programs run unmodified; we only read their --version output. Thread-safe: the cache has a lock.
#include "core/vec.h"

constexpr u32 HARNESS_ENV_MAX = 4;

struct HarnessLaunch {
    u8 harness;                 // Harness
    bool found;                 // cmdline is usable
    bool via_npx;               // the adapter runs through npx (downloads on first use)
    bool npx_cache;             // node runs the copy npx keeps in its cache
    bool overridden;           // test / dev override (harness_set_override, ADE_HARNESS_CMD)
    char cmdline[2048];         // for acp_start
    char adapter[512];          // adapter program (or npx) path
    char vendor_exe[512];       // claude.exe / codex.exe / agy.exe ("" when not found)
    char vendor_version[64];    // first line of `<vendor> --version` ("" unknown)
    char note[256];             // why a fallback was taken ("claude 2.1.322 is older than 2.1.328: ...")
    char install_hint[256];     // when !found: what to install
    char install_url[128];
    char env[HARNESS_ENV_MAX][600];     // "NAME=VALUE" to add to the agent's environment
    u32 env_count;
};

// Detects (cached after the first call; `refresh` forces a new scan). May run processes (--version, ≤ 5 s each):
// call from a worker, or use harness_detect_cached on the UI thread.
bool harness_detect(u8 harness, HarnessLaunch* out, bool refresh = false);
// The cached result without blocking; false (out->found = false) when no scan finished yet. Starts a background
// scan of every harness when none ran / runs (`wake` is called when it lands; may be null).
bool harness_detect_cached(u8 harness, HarnessLaunch* out, void (*wake)() = nullptr);
void harness_detect_reset();

// Tests / dev: every harness launches this command line instead (null = off). ADE_HARNESS_CMD does the same.
void harness_set_override(const char* cmdline);
// Tests: vendor programs, adapters and npx are looked up only in this folder instead of PATH (null = PATH again).
// Forgets the cached scan.
void harness_set_search_dir(const char* dir);
// The folder set above ("" = PATH). Copied into out.
void harness_search_dir(char* out, u32 cap);

// Command line for `prog args...` (NUL-terminated in out); .cmd / .bat shims (npm) run through cmd.exe /d /s /c.
void harness_build_cmdline(Vec<char>* out, const char* prog, const char* const* args, u32 n);

// "2.1.322 (Claude Code)" → 2001322 style number (major * 1e6 + minor * 1e3 + patch); 0 when unparsable. Pure.
u64 harness_version_number(const char* text);
const char* harness_name(u8 harness);       // "Claude Code", "Codex", "Antigravity"
