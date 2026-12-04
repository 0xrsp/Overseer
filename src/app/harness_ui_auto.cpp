// Default-login harness accounts in the GUI (app/harness_ui.h): the auto-add on start, "Scan for agents", and the
// login line of harness accounts. Detection and status checks run in the background (acct/harness_auto.h); the
// vendors' logins are never read here.
#include "acct/harness_auto.h"
#include "acct/harness_detect.h"
#include "app/app.h"
#include "app/harness_ui.h"
#include "app/panel.h"
#include "app/state.h"
#include "config/file_io.h"
#include "core/str.h"
#include "project/paths.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
enum Pending : u8 { PEND_NONE, PEND_START, PEND_SCAN };
}

static u8 s_pending;
static bool s_started;
static char s_scan_msg[256];

// A start-up auto-add must not run over an accounts.ini that exists but couldn't be read (it would be saved over).
static bool accounts_file_ok() {
    char path[PATH_CAP];
    if (!paths_config_file("accounts.ini", path, sizeof(path)) || !path_is_file(path)) return true;
    u32 len = 0;
    char* text = file_read_all(path, 4 * MiB, &len);
    free(text);
    return text != nullptr;
}

static void scan_message(const u8* res, u8 installed) {
    char added[160] = "", have[160] = "";
    for (u8 h = HARNESS_NONE + 1; h < HARNESS_COUNT; ++h) {
        char* list = res[h] == HAUTO_ADDED || res[h] == HAUTO_ADOPTED ? added : res[h] == HAUTO_HAVE ? have : nullptr;
        if (!list) continue;
        if (list[0]) str_append(list, 160, ", ");
        str_append(list, 160, harness_name(h));
    }
    if (!installed) str_copy(s_scan_msg, sizeof(s_scan_msg), "No agent found: claude, codex and agy aren't on PATH.");
    else if (added[0]) snprintf(s_scan_msg, sizeof(s_scan_msg), "Added: %s (your normal login).", added);
    else if (!have[0]) str_copy(s_scan_msg, sizeof(s_scan_msg), "Couldn't add an account for the agents found.");
    else snprintf(s_scan_msg, sizeof(s_scan_msg), "Nothing new: %s already %s an account with your normal login.", have,
                  strchr(have, ',') ? "have" : "has");
}

void harness_ui_scan() {
    harness_detect_reset();
    s_pending = PEND_SCAN;
    s_scan_msg[0] = 0;
    app_wake();
}

bool harness_ui_scanning() { return s_pending != PEND_NONE; }
const char* harness_ui_scan_message() { return s_scan_msg; }

APP_HOOK(harness_auto_frame, HOOK_FRAME) {
    if (!s_started) {           // first frame: state is loaded (HOOK_INIT)
        s_started = true;
        if (accounts_file_ok()) s_pending = PEND_START;
    }
    if (s_pending == PEND_NONE) return;
    u8 installed = 0;
    if (!harness_auto_installed(&installed, app_wake)) return;
    u8 res[HARNESS_COUNT];
    const bool scan = s_pending == PEND_SCAN;
    s_pending = PEND_NONE;
    if (harness_auto_apply(&g_accounts, installed, scan, res)) state_accounts_changed();
    if (scan) scan_message(res, installed);
    app_wake();
}

u8 harness_ui_login_text(const Account* a, u32 max_age_ms, char* out, u32 cap) {
    HarnessLogin st;
    harness_login_get(a, max_age_ms, &st, app_wake);
    switch (st.state) {
        case HLOGIN_CHECKING: str_copy(out, cap, "Checking…"); break;
        case HLOGIN_SIGNED_IN:
            if (st.who[0] && st.method[0]) snprintf(out, cap, "Signed in as %s (%s)", st.who, st.method);
            else if (st.who[0]) snprintf(out, cap, "Signed in as %s", st.who);
            else if (st.method[0]) snprintf(out, cap, "Signed in (%s)", st.method);
            else str_copy(out, cap, "Signed in");
            break;
        case HLOGIN_SIGNED_OUT: str_copy(out, cap, "Not signed in"); break;
        default:
            if (st.detail[0]) snprintf(out, cap, "Unknown: %s", st.detail);
            else str_copy(out, cap, "Unknown");
            break;
    }
    return st.state;
}
