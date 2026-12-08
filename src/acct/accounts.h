#pragma once
// Accounts (DESIGN.md §4): the table persisted in accounts.ini (config dir; never secrets), secrets in Windows
// Credential Manager, harness config folders. UI-thread owned (only usage.h is thread-safe).
//
// accounts.ini: [Accounts] NextId=, AutoAdded=claude,codex,agy, then one [Account] section per row (Id, Provider,
// Kind, Harness, Flags, Label, BaseUrl, ConfigDir, Color, Created, LastUsed, Model, Effort). Ids are monotonic and never
// reused (NextId persists past removals); rows with a bad / duplicate id or unknown kind are dropped on load.
#include "zc/vec.h"
#include "llm/ids.h"

enum AcctKind : u8 {
    ACCT_API_KEY,           // native loop; key in Credential Manager
    ACCT_CHATGPT,           // native loop; Sign in with ChatGPT tokens in Credential Manager (ChatGptTokens)
    ACCT_HARNESS,           // ACP harness; own config dir; vendor-managed login (never read by us)
    ACCT_CLOUD,             // Bedrock / Vertex / Foundry (later)
    ACCT_KIND_COUNT
};

enum Harness : u8 { HARNESS_NONE, HARNESS_CLAUDE, HARNESS_CODEX, HARNESS_AGY, HARNESS_COUNT };

enum AcctFlags : u8 {
    AF_DISABLED = 1,        // hidden from the composer's account picker
    AF_ROTATE = 2,          // API keys: in the rotation pool on rate limits (own keys only, DESIGN §1)
    AF_VENDOR_LOGIN = 4,    // harness: the vendor's default login in place (~\.claude, ~\.codex, Antigravity's global
                            // one): no config dir, no environment override, never deleted by us. One per harness.
};

struct Account {
    u32 id;                 // 1.., never reused; 0 = none
    u8 provider;            // Provider (PROV_HARNESS for harness accounts)
    u8 kind;                // AcctKind
    u8 harness;             // Harness (ACCT_HARNESS only)
    u8 flags;               // AcctFlags
    u8 effort;              // default effort for this account (EFF_DEFAULT = none)
    char label[64];         // "Work Max", "Personal key", ...
    char base_url[256];     // override (proxy, compat endpoint)
    char config_dir[512];   // ACCT_HARNESS (Claude / Codex): <data dir>\harness\<id>
    char model[64];         // default model for this account ("" = none)
    u32 color;              // chip color (0xAABBGGRR, ImGui order)
    u64 created_ms, last_used_ms;   // unix ms
};

struct AcctTable {
    Vec<Account> rows;
    u32 next_id;            // next id to hand out (>= 1)
    u8 auto_added;          // bit (1 << Harness): its vendor-login account was auto-added once (acct/harness_auto.h)
};

const char* acct_kind_id(u8 kind);          // "api_key", "chatgpt", "harness", "cloud"
u8 acct_kind_from_id(const char* id);       // ACCT_KIND_COUNT when unknown
const char* harness_id(u8 h);               // "", "claude", "codex", "agy"
u8 harness_from_id(const char* id);         // HARNESS_NONE when unknown

void acct_free(AcctTable* t);
// Pure text <-> table (the table is cleared first by parse).
void acct_parse(AcctTable* t, const char* text, u64 len);
void acct_write(const AcctTable* t, Vec<char>* out);
// accounts.ini in the config dir (path8 = null) or the given file. Load: empty table when missing.
bool acct_load(AcctTable* t, const char* path8 = nullptr);
bool acct_save(const AcctTable* t, const char* path8 = nullptr);

// Adds a copy of `proto` with a fresh id and created_ms; returns the id (0 on failure). ACCT_HARNESS: provider is set
// to PROV_HARNESS; Claude / Codex get their config folder created (config_dir) unless AF_VENDOR_LOGIN (no folder; a
// second vendor-login account of the same harness is refused); Antigravity has one global login per Windows user
// (DESIGN §1), so a second AGY account is refused. AF_VENDOR_LOGIN is dropped for non-harness kinds.
u32 acct_add(AcctTable* t, const Account* proto);
// Removes the row and deletes its Credential Manager secret. A harness config folder is left on disk (it holds the
// vendor's login; the GUI may offer to delete it); ids are never reused so it can't be picked up by another account.
bool acct_remove(AcctTable* t, u32 id);
// The vendor-login (AF_VENDOR_LOGIN) account of `harness`, null when none.
Account* acct_vendor_login(AcctTable* t, u8 harness);
// The config folder removing this account may also delete: only a Claude / Codex account's own folder directly under
// <data dir>\harness\ (no "..", no deeper path). False for AF_VENDOR_LOGIN (the vendor's default folder is never
// ours), Antigravity and non-harness accounts.
bool acct_owned_harness_dir(const Account* a, char* out, u32 cap);
// The same check for a bare path: directly under <data dir>\harness\.
bool acct_harness_dir_is_ours(const char* dir);
Account* acct_find(AcctTable* t, u32 id);
const Account* acct_find(const AcctTable* t, u32 id);
// Ids of the accounts of `provider` (in table order); returns the count (may exceed cap; only cap are written).
u32 acct_by_provider(const AcctTable* t, u8 provider, u32* ids, u32 cap);
void acct_touch(AcctTable* t, u32 id);      // last_used_ms = now

// Harness environment for starting the agent: CLAUDE_CONFIG_DIR / CODEX_HOME = config_dir. False (name = "") for
// AF_VENDOR_LOGIN accounts (the CLI uses its default folder, exactly as in the user's terminal), Antigravity (global
// login) and non-harness accounts.
bool acct_harness_env(const Account* a, char* name, u32 name_cap, char* value, u32 value_cap);

// ---- secrets (Windows Credential Manager, CRED_TYPE_GENERIC, persist local machine) ----
// Target "<prefix>acct/<id>" (+ "/2".. "/8" for blobs over one credential's 2560 bytes). Prefix defaults to
// "multi-acc-ade/"; the app sets paths_cred_prefix(), tests "multi-acc-ade-test/". Callers SecureZeroMemory buffers
// that held a secret.
void acct_set_cred_prefix(const char* prefix);
const char* acct_cred_prefix();
constexpr u32 ACCT_SECRET_MAX = 8 * 2560;
bool acct_secret_set(u32 id, const char* secret, u32 len);
// Copies the secret into out (NUL-terminated). False when missing / doesn't fit.
bool acct_secret_get(u32 id, char* out, u32 cap, u32* len);
bool acct_secret_delete(u32 id);            // true when nothing is left
// Deletes every generic credential whose target starts with `prefix` (must end in '/') and that `drop` accepts (all
// when null). For test runs clearing what they left behind. Returns how many were deleted.
u32 acct_secret_purge(const char* prefix, bool (*drop)(const char* target, void* user) = nullptr, void* user = nullptr);

// ACCT_CHATGPT secret: a JSON blob {access_token, refresh_token, expires_at, account_id}, just stored.
struct ChatGptTokens {
    char access_token[8192];
    char refresh_token[2048];
    u64 expires_at;         // unix seconds
    char account_id[128];
};
bool acct_chatgpt_set(u32 id, const ChatGptTokens* tok);
bool acct_chatgpt_get(u32 id, ChatGptTokens* tok);
