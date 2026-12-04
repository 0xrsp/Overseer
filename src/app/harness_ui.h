#pragma once
// Harness agents in the GUI (UI thread): status per harness for the accounts manager, the "Harness agents" window
// (View menu: detected command, versions, install hints, accounts using each), and the model catalog of harness
// accounts (what the agent advertised at its last session/new; model_catalog_harness.cpp).
#include "app/model_catalog.h"
#include "core/types.h"

struct Account;

struct HarnessUiStatus {
    bool scanned;               // detection finished (false: running in the background, try next frame)
    bool installed;             // a launch command was found
    bool via_npx;               // the adapter runs through npx (downloads on first use)
    bool npx_cache;             // node runs the copy npx keeps in its cache
    char command[512];          // command line that starts the agent (shortened)
    char vendor_exe[512];       // claude.exe / codex.exe / agy.exe, "" when missing
    char vendor_version[64];
    char note[256];             // fallback taken (old claude → bundled Claude Code, ...)
    char install_hint[256];     // when !installed
    char install_url[128];
    char agent_version[64];     // "Claude Agent ACP 0.x" from the last start this run ("" none)
    char last_error[512];       // last start / turn failure this run ("" none)
};

// Never blocks: the first call starts a background scan (the UI wakes when it lands).
bool harness_ui_status(u8 harness, HarnessUiStatus* out);
// Forgets the scan (after installing something); the next status call scans again.
void harness_ui_rescan();
void harness_ui_open();

// ---- default-login accounts (harness_ui_auto.cpp, acct/harness_auto.h) ----
// On start (first frame) installed vendor CLIs get their AF_VENDOR_LOGIN account unless it was removed before.
// "Scan for agents": detects again and adds the missing ones, also removed ones. Never blocks.
void harness_ui_scan();
bool harness_ui_scanning();
const char* harness_ui_scan_message();      // result of the last explicit scan ("" none)
// Login line for a harness account: "Signed in as …" / "Not signed in" / "Unknown" (+ color), from the vendor's
// own status command run in the background (acct/harness_auto.h). max_age_ms: re-check when older (0 = once).
// Returns the HarnessLoginState.
u8 harness_ui_login_text(const Account* a, u32 max_age_ms, char* out, u32 cap);

// ---- model catalog of harness accounts (model_catalog_harness.cpp) ----
// Models the agent advertised for this account (first = the agent's current), synthesized as CatalogEntry rows
// (provider PROV_HARNESS, MF_FROM_API, effort mask from the agent's thought levels). 0 until the account's first
// session reached the agent; catalog_harness_hint says so.
u32 catalog_harness_models(u32 account_id, CatalogEntry* out, u32 cap);
const char* catalog_harness_hint(u32 account_id);      // "" when models are known
// Effort bits (llm/ids.h) the agent's thought levels map to; 0 = no effort control advertised.
u8 catalog_harness_effort_mask(u32 account_id);
// Display name of an effort value the agent advertised ("high" → "High"); value null = the agent's current one
// as cached at its last session. "" when unknown.
void catalog_harness_effort_name(u32 account_id, const char* value, char* out, u32 cap);
// Mode choices the agent advertised (id / display name); returns the count written.
u32 catalog_harness_modes(u32 account_id, char (*ids)[128], char (*names)[128], u32 cap);
