// Plan usage of harness accounts on demand (agent/harness.h harness_usage_refresh): Claude Code answers a prompt
// that is exactly `/usage` locally (claude-agent-acp renders the SDK's structured usage as markdown; no model
// turn). A short-lived agent with the account's environment runs it in a scratch folder in a throw-away ACP
// session that gets a title first (the adapter would otherwise ask a small model for one after the turn) and is
// deleted afterwards. The answer is parsed into acct/plan_usage.h.
#include "acct/accounts.h"
#include "acct/harness_detect.h"
#include "acct/plan_usage.h"
#include "agent/harness.h"
#include "acp/acp.h"
#include "config/file_io.h"
#include "core/json.h"
#include "core/str.h"
#include "llm/transcript.h"
#include "project/paths.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 ANSWER_MAX = 64 * 1024;
constexpr u32 PROMPT_WAIT_MS = 60000;

struct UsageJob {
    Account account;
    SRWLOCK lock;
    char sid[128];
    Vec<char> text;             // agent message chunks of the /usage turn (lock)
    HANDLE done_ev;
    u8 stop;
    char error[600];
    void (*on_done)();
};

void on_update(void* user, const AcpUpdate* u) {
    UsageJob* j = (UsageJob*)user;
    if (u->kind != ACP_UPD_AGENT_CHUNK || u->content.type != ACP_TEXT) return;
    AcquireSRWLockExclusive(&j->lock);
    if ((!j->sid[0] || !u->session_id || !strcmp(u->session_id, j->sid)) && j->text.count + u->content.text_len < ANSWER_MAX)
        buf_append(&j->text, u->content.text, u->content.text_len);
    ReleaseSRWLockExclusive(&j->lock);
}

void on_prompt(void* user, u8 stop, const char* error) {
    UsageJob* j = (UsageJob*)user;
    j->stop = stop;
    str_copy(j->error, sizeof(j->error), error ? error : "");
    SetEvent(j->done_ev);
}

void finish(UsageJob* j, const char* note) {
    const u64 now = tr_now_ms();
    plan_usage_set_note(j->account.id, note, false, now);
    plan_usage_set_refreshing(j->account.id, false, now);
    if (j->on_done) j->on_done();
}

// First line of an error, without the method prefix.
void first_line(const char* s, char* out, u32 cap) {
    const char* p = strstr(s, ": ");
    if (p && !strncmp(s, "session/", 8)) s = p + 2;
    u32 n = 0;
    while (s[n] && s[n] != '\n' && n + 1 < cap) ++n;
    memcpy(out, s, n);
    out[n] = 0;
}

void run(UsageJob* j) {
    const Account* a = &j->account;
    char note[300];
    HarnessLaunch* l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
    if (!l) {
        finish(j, "Out of memory");
        return;
    }
    if (!harness_detect(a->harness, l)) {
        snprintf(note, sizeof(note), "%s isn't set up on this computer.", harness_name(a->harness));
        free(l);
        finish(j, note);
        return;
    }
    char dir[1024];
    if (!paths_data_file("harness-usage", dir, sizeof(dir)) || !dir_create_all(dir)) {
        free(l);
        finish(j, "Couldn't create the scratch folder for the usage check.");
        return;
    }
    char env0[700], var[64], val[512];
    const char* envs[1 + HARNESS_ENV_MAX];
    u32 env_count = 0;
    if (acct_harness_env(a, var, sizeof(var), val, sizeof(val))) {
        snprintf(env0, sizeof(env0), "%s=%s", var, val);
        envs[env_count++] = env0;
    }
    for (u32 i = 0; i < l->env_count && env_count < ARRAY_COUNT(envs); ++i) envs[env_count++] = l->env[i];
    AcpOpts o = {};
    o.cmdline = l->cmdline;
    o.cwd = dir;
    o.env = envs;
    o.env_count = env_count;
    o.start_timeout_ms = l->via_npx ? 300000 : 60000;
    o.request_timeout_ms = 60000;
    o.events.user = j;
    o.events.on_update = on_update;
    char err[700];
    AcpClient* c = acp_start(&o, err, sizeof(err));
    free(l);
    if (!c) {
        char line[300];
        first_line(err, line, sizeof(line));
        snprintf(note, sizeof(note), "Couldn't start %s: %s", harness_name(a->harness), line);
        finish(j, note);
        return;
    }
    AcpSessionParams sp = {};
    sp.cwd = dir;
    AcpSessionInfo* info = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    if (!info || !acp_session_new(c, &sp, info, err, sizeof(err))) {
        char line[300];
        first_line(info ? err : "out of memory", line, sizeof(line));
        snprintf(note, sizeof(note), strstr(err, "-32000") || strstr(err, "uthenticat") ? "Sign in first (%s)" : "Usage check failed: %s", line);
        free(info);
        acp_close(c);
        finish(j, note);
        return;
    }
    AcquireSRWLockExclusive(&j->lock);
    str_copy(j->sid, sizeof(j->sid), info->session_id);
    ReleaseSRWLockExclusive(&j->lock);
    free(info);
    char terr[256];
    acp_session_set_title(c, j->sid, "multi-acc-ade usage check", terr, sizeof(terr));     // best effort (see top)
    AcpBlock b = {};
    b.type = ACP_TEXT;
    b.text = "/usage";
    bool answered = false;
    if (acp_prompt_async(c, j->sid, &b, 1, on_prompt, j, err, sizeof(err))) {
        answered = WaitForSingleObject(j->done_ev, PROMPT_WAIT_MS) == WAIT_OBJECT_0;
        if (!answered) {
            acp_cancel(c, j->sid);
            WaitForSingleObject(j->done_ev, 5000);
        }
    }
    acp_session_delete(c, j->sid, terr, sizeof(terr));         // best effort: keep the vendor's session list clean
    acp_close(c);          // runs a still-pending prompt callback
    AcquireSRWLockExclusive(&j->lock);
    vec_push(&j->text, '\0');
    ReleaseSRWLockExclusive(&j->lock);
    if (!answered) {
        finish(j, "The agent didn't answer /usage in time.");
        return;
    }
    if (j->stop == ACP_STOP_ERROR) {
        char line[300];
        first_line(j->error, line, sizeof(line));
        snprintf(note, sizeof(note), "Usage check failed: %s", line);
        finish(j, note);
        return;
    }
    PlanUsage* parsed = (PlanUsage*)calloc(1, sizeof(PlanUsage));
    const u64 now = tr_now_ms();
    if (parsed && plan_parse_usage_text(j->text.data, j->text.count ? j->text.count - 1 : 0, now, parsed)) {
        plan_usage_set_windows(a->id, parsed, now);
        free(parsed);
        finish(j, "");
        return;
    }
    if (parsed && parsed->plan[0]) plan_usage_set_windows(a->id, parsed, now);
    free(parsed);
    char line[200];
    first_line(j->text.count > 1 ? j->text.data : "no answer", line, sizeof(line));
    snprintf(note, sizeof(note), "No plan limits in the answer to /usage (%s).", line);
    finish(j, note);
}

DWORD WINAPI usage_thread(void* p) {
    UsageJob* j = (UsageJob*)p;
    run(j);
    CloseHandle(j->done_ev);
    vec_free(&j->text);
    free(j);
    return 0;
}

}  // namespace

bool harness_usage_refresh(const Account* a, u32 min_age_ms, void (*on_done)()) {
    if (!a || a->kind != ACCT_HARNESS) return false;
    const u64 now = tr_now_ms();
    if (a->harness != HARNESS_CLAUDE) {
        // Hook for Codex / Antigravity: their ACP adapters report no plan usage today.
        char note[160];
        snprintf(note, sizeof(note), "%s doesn't report plan usage to other apps.", harness_name(a->harness));
        plan_usage_set_note(a->id, note, true, now);
        return false;
    }
    if (!plan_usage_begin_refresh(a->id, min_age_ms, now)) return false;
    UsageJob* j = (UsageJob*)calloc(1, sizeof(UsageJob));
    if (j) {
        j->account = *a;
        j->on_done = on_done;
        InitializeSRWLock(&j->lock);
        j->done_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    HANDLE t = j && j->done_ev ? CreateThread(nullptr, 0, usage_thread, j, 0, nullptr) : nullptr;
    if (!t) {
        if (j && j->done_ev) CloseHandle(j->done_ev);
        free(j);
        plan_usage_set_refreshing(a->id, false, now);
        return false;
    }
    CloseHandle(t);
    return true;
}
