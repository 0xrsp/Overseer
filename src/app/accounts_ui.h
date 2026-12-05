#pragma once
// Accounts manager internals, shared by accounts_ui*.cpp. The opener is in app/windows.h.
#include "acct/accounts.h"
#include "core/types.h"

struct ModelFetch;

// Opens the manager with an account selected (0 = the "Add account" form).
void accounts_ui_open_at(u32 account_id);
// Opens the Add form with a provider choice (0 Anthropic .. 4 Harness agent).
void accounts_ui_open_add(u8 choice);
bool accounts_ui_is_open();

// Add form (accounts_ui_add.cpp). The provider choice indexes ADD_CHOICES there.
struct AcctAddForm {
    u8 choice;                  // 0 Anthropic, 1 OpenAI, 2 Google, 3 OpenAI-compatible, 4 Harness agent
    u8 kind;                    // ACCT_API_KEY / ACCT_CHATGPT / ACCT_HARNESS
    u8 harness;                 // HARNESS_CLAUDE / CODEX / AGY
    char label[64];
    u32 color;
    char base_url[256];
    char key[1024];             // wiped after use
    bool label_edited;
    ModelFetch* test;           // Test button request
    char test_msg[256];
    u8 test_state;              // 0 none, 1 running, 2 ok, 3 failed
    char err[256];
};
void acct_add_form_reset(AcctAddForm* f, u8 choice);
void acct_add_form_free(AcctAddForm* f);
// Draws the form; returns the new account's id once added (0 otherwise).
u32 acct_add_form_draw(AcctAddForm* f);

// Detail pane of an existing account (accounts_ui_detail.cpp / accounts_ui_harness.cpp).
void acct_detail_draw(Account* a);
void acct_detail_reset();       // selection changed: forget key buffers / cached status
void acct_harness_draw(Account* a, f32 label_w);
void acct_harness_reset();
// Harness binary on PATH ("claude.exe" / ".cmd", ...); cached until acct_harness_reset. False when not installed.
bool acct_harness_exe(u8 harness, char* out, u32 cap);
const char* acct_harness_docs_url(u8 harness);

// Removal (accounts_ui.cpp): opens the confirmation popup.
void accounts_ui_ask_remove(u32 account_id);
// Deletes a harness config folder (to the Recycle Bin), only when it lies under <data dir>\harness\.
bool acct_delete_harness_dir(const char* dir, char* err, u32 cap);

// Shared helpers.
f32 acct_ui_label_w();
// Warning row under a base URL field when it is plain http:// to a non-loopback host (the key would go unencrypted).
void acct_ui_base_url_warning(const char* url, f32 label_w);
void acct_ui_changed();         // state_accounts_changed + wake
