// Chat titles (agent/title.h): sess_send titles a session from its first prompt right away and starts one
// background job that asks a fast model for a short name, replacing the provisional title unless it was renamed
// meanwhile.
//
// Where the name comes from:
// - API key / Sign in with ChatGPT accounts: one request on the session's own account with the provider's fast
//   model (title_model), else the session's model. Replay accounts read <replay dir>\title\1.sse.
// - Claude Code accounts: `claude -p --model haiku` (no tools, hooks, MCP or saved session; the account's config
//   dir; `<data>\harness-title`; prompt on stdin).
// - Codex accounts: `codex exec --skip-git-repo-check --ephemeral --sandbox read-only` with `gpt-5.4-mini` (else
//   the session's model / default), the account's `CODEX_HOME`, `<data>\harness-title`, prompt on stdin, `-o` file.
// - Antigravity accounts: `agy --sandbox --model gemini-4-hydrogen --effort low` (else the session's model /
//   default), no slash commands, `<data>\harness-title`, prompt in `--print=...`.
// The job runs on its own thread next to the turn; sess_close stops and joins it (title_stop).
#include "acct/harness_detect.h"
#include "acct/usage.h"
#include "agent/cost.h"
#include "agent/loop_internal.h"
#include "zc/proc.h"
#include "agent/replay.h"
#include "agent/title.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "llm/models.h"
#include "zc/http.h"
#include "project/paths.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct TitleJob {
    AgentSession* s;                // the titled session: sess_close joins the job before freeing it
    Account account;
    char model[96];                 // the session's model (fallback when the fast one fails)
    char* prompt;                   // the first prompt (heap)
    char provisional[256];          // the title set at send: replaced only while it is still this
    HANDLE thread;
    CRITICAL_SECTION cs;            // guards cancel / req / proc_live against title_stop
    volatile bool cancel;
    AgentSession* req;              // ephemeral session of the request in flight (native)
    Proc proc;                      // harness CLI in flight (Claude / Codex / Antigravity)
    bool proc_live;
};

namespace {

constexpr u32 MSG_CAP = 4600;
constexpr u32 FULL_MSG_CAP = MSG_CAP + 512;
constexpr u32 CLI_WAIT_MS = 60000;
constexpr u32 REPLY_MAX = 4096;

void free_job(TitleJob* j) {
    DeleteCriticalSection(&j->cs);
    free(j->prompt);
    free(j);
}

// Text blocks of the answer into `reply`; usage booked on the titled session and the account.
void take_answer(TitleJob* j, StreamAccum* a, const char* model, Vec<char>* reply) {
    for (u32 i = 0; i < a->count; ++i)
        if (a->blocks[i].kind == PART_TEXT && a->blocks[i].text.count && reply->count + a->blocks[i].text.count < REPLY_MAX)
            buf_append(reply, a->blocks[i].text.data, a->blocks[i].text.count);
    const Usage u = a->usage;
    if (!u.input && !u.output && !u.cache_read && !u.cache_write) return;
    const u64 cost = cost_micro_usd(j->account.provider, a->model[0] ? a->model : model, &u);
    AgentSession* s = j->s;
    AcquireSRWLockExclusive(&s->lock);
    usage_accumulate(&s->status.usage_total, &u);
    s->status.cost_micro_usd += cost;
    ReleaseSRWLockExclusive(&s->lock);
    usage_add(j->account.id, &u, cost);
}

// One request with `model` on the session's account (loop_exchange: auth, retries, replay).
bool ask_native(TitleJob* j, const char* model, Vec<char>* reply) {
    AgentSession* r = loop_session_alloc();
    StreamAccum* a = (StreamAccum*)calloc(1, sizeof(StreamAccum));
    char* msg = (char*)malloc(MSG_CAP);
    Transcript t = {};
    bool ok = false;
    if (r && a && msg) {
        r->ephemeral = true;
        r->cur.account = j->account;
        EnterCriticalSection(&j->cs);
        const bool go = !j->cancel;
        if (go) j->req = r;
        LeaveCriticalSection(&j->cs);
        title_user_message(j->prompt, msg, MSG_CAP);
        const u32 m = go ? tr_add_msg(&t, ROLE_USER, PROV_NONE, j->account.id) : ~0u;
        if (m != ~0u && tr_add_text(&t, m, msg, (u32)strlen(msg))) {
            ModelCaps scratch;
            const ModelCaps* caps = model_caps(j->account.provider, model, &scratch);
            RequestOpts o = {};
            o.model = model;
            o.effort = model_effort(caps, EFF_NONE);
            o.max_output = o.effort == EFF_NONE || o.effort == EFF_DEFAULT ? 256 : 2048;    // room for a little thinking
            o.system_cached = title_system_prompt();
            o.system_rest = "";
            o.flags = REQ_NO_CACHE;
            ReqResult rr = {};
            loop_exchange(r, &t, &o, a, "title", 1, &rr);
            ok = rr.outcome == RO_OK;
            take_answer(j, a, model, reply);
        }
        EnterCriticalSection(&j->cs);
        j->req = nullptr;
        LeaveCriticalSection(&j->cs);
    }
    tr_free(&t);
    free(msg);
    if (a) {
        accum_free(a);
        free(a);
    }
    if (r) loop_session_free(r);
    return ok;
}

// Runs `exe` with `args` in `dir` (`<data>\harness-title`) and the account's harness env. Writes `stdin_text`
// when non-null; captures `out_file` (falling back to stdout) when non-null, else stdout.
bool run_cli(TitleJob* j, const char* exe, const char* dir, const char* const* args, u32 arg_count, const char* stdin_text,
             const char* out_file, Vec<char>* reply) {
    reply->count = 0;
    if (out_file && out_file[0]) file_delete(out_file);
    char env0[700] = "", var[64], val[512];
    const char* envs[1];
    u32 env_count = 0;
    if (acct_harness_env(&j->account, var, sizeof(var), val, sizeof(val))) {
        snprintf(env0, sizeof(env0), "%s=%s", var, val);
        envs[env_count++] = env0;
    }
    Vec<char> cmd = {};
    harness_build_cmdline(&cmd, exe, args, arg_count);
    ProcOpts o = {};
    o.search = PROC_SEARCH_SYSTEM;     // Windows' search minus the current directory
    o.cmdline = cmd.data;
    o.cwd = dir;
    o.env = envs;
    o.env_count = env_count;
    o.flags = PROC_STDERR_SEPARATE | (stdin_text ? PROC_STDIN_PIPE : 0);
    char err[300];
    EnterCriticalSection(&j->cs);
    bool ok = !j->cancel && cmd.data && proc_spawn(&j->proc, &o, err, sizeof(err));
    j->proc_live = ok;
    LeaveCriticalSection(&j->cs);
    vec_free(&cmd);
    if (!ok) return false;
    if (stdin_text) {
        proc_write(&j->proc, stdin_text, (u32)strlen(stdin_text));
        proc_close_stdin(&j->proc);
    }
    i32 code = -1;
    ok = proc_wait(&j->proc, CLI_WAIT_MS, &code) && code == 0;
    if (!ok) proc_kill(&j->proc);
    proc_wait_output(&j->proc, 2000);
    Vec<char> out = {};
    proc_take(&j->proc, &out);
    EnterCriticalSection(&j->cs);
    j->proc_live = false;
    proc_close(&j->proc);
    LeaveCriticalSection(&j->cs);
    if (out_file && out_file[0]) {
        if (ok) {
            u32 got = 0;
            if (char* text = file_read_all(out_file, REPLY_MAX, &got)) {
                if (got && got < REPLY_MAX) buf_append(reply, text, got);
                free(text);
            }
        }
        file_delete(out_file);
    }
    if (ok && !reply->count && out.count && out.count < REPLY_MAX) buf_append(reply, out.data, out.count);
    vec_free(&out);
    return ok && reply->count > 0;
}

bool prepare_cli(u8 harness, HarnessLaunch** out_l, char* dir, u32 dir_cap) {
    *out_l = (HarnessLaunch*)calloc(1, sizeof(HarnessLaunch));
    return *out_l && harness_detect(harness, *out_l) && (*out_l)->vendor_exe[0] &&
           paths_data_file("harness-title", dir, dir_cap) && dir_create_all(dir);
}

bool build_combined_prompt(const char* raw, char* out, u32 cap) {
    char* msg = (char*)malloc(MSG_CAP);
    if (!msg) return false;
    title_user_message(raw, msg, MSG_CAP);
    const int n = snprintf(out, cap, "%s\n\n%s", title_system_prompt(), msg);
    free(msg);
    return n > 0 && (u32)n < cap;
}

// Claude Code: `claude -p` with the account's config dir; the message goes in on stdin.
bool ask_claude(TitleJob* j, Vec<char>* reply) {
    HarnessLaunch* l = nullptr;
    char* msg = (char*)malloc(MSG_CAP);
    char dir[1024];
    bool ok = msg && prepare_cli(HARNESS_CLAUDE, &l, dir, sizeof(dir));
    if (ok) {
        title_user_message(j->prompt, msg, MSG_CAP);
        const char* const args[] = {
            "-p", "--model", "haiku", "--tools", "", "--no-session-persistence", "--strict-mcp-config", "--disable-slash-commands",
            "--settings", "{\"disableAllHooks\":true}", "--system-prompt", title_system_prompt(), "--output-format", "text",
        };
        ok = run_cli(j, l->vendor_exe, dir, args, ARRAY_COUNT(args), msg, nullptr, reply);
    }
    free(msg);
    free(l);
    return ok;
}

// Codex: `codex exec` (ephemeral, read-only, prompt on stdin, answer from -o file); fast model, else session / default.
bool ask_codex(TitleJob* j, Vec<char>* reply) {
    HarnessLaunch* l = nullptr;
    char* prompt = (char*)malloc(FULL_MSG_CAP);
    char dir[1024], out_file[1100];
    bool ok = prompt && prepare_cli(HARNESS_CODEX, &l, dir, sizeof(dir)) && build_combined_prompt(j->prompt, prompt, FULL_MSG_CAP) &&
              snprintf(out_file, sizeof(out_file), "%s\\codex-%lu-%llu.txt", dir, (unsigned long)GetCurrentThreadId(),
                       (unsigned long long)GetTickCount64()) < (int)sizeof(out_file);
    if (ok) {
        auto run_with = [&](const char* model) {
            const char* args[16];
            u32 n = 0;
            args[n++] = "exec";
            args[n++] = "--skip-git-repo-check";
            args[n++] = "--ephemeral";
            args[n++] = "--sandbox";
            args[n++] = "read-only";
            char eff_cfg[64];
            if (model && model[0]) {
                args[n++] = "--model";
                args[n++] = model;
                ModelCaps scratch;
                const ModelCaps* caps = model_caps(PROV_OPENAI, model, &scratch);
                const u8 eff = model_effort(caps, EFF_NONE);
                if (eff != EFF_DEFAULT) {
                    snprintf(eff_cfg, sizeof(eff_cfg), "model_reasoning_effort=\"%s\"", effort_id(eff));
                    args[n++] = "-c";
                    args[n++] = eff_cfg;
                }
            }
            args[n++] = "-o";
            args[n++] = out_file;
            args[n++] = "-";
            return run_cli(j, l->vendor_exe, dir, args, n, prompt, out_file, reply);
        };
        const char* fast = title_model(PROV_OPENAI);
        ok = fast[0] && run_with(fast);
        if (!ok && !j->cancel) {
            const char* fb = j->model[0] && strcmp(fast, j->model) ? j->model : nullptr;
            ok = run_with(fb);
        }
    }
    free(prompt);
    free(l);
    return ok;
}

// Antigravity: `agy --sandbox --disable-slash-commands --output-format text --print=...`; fast model, else session / default.
bool ask_agy(TitleJob* j, Vec<char>* reply) {
    HarnessLaunch* l = nullptr;
    char* prompt = (char*)malloc(FULL_MSG_CAP);
    char* print_arg = (char*)malloc(FULL_MSG_CAP + 16);
    char dir[1024];
    bool ok = prompt && print_arg && prepare_cli(HARNESS_AGY, &l, dir, sizeof(dir)) &&
              build_combined_prompt(j->prompt, prompt, FULL_MSG_CAP) &&
              snprintf(print_arg, FULL_MSG_CAP + 16, "--print=%s", prompt) < (int)(FULL_MSG_CAP + 16);
    if (ok) {
        auto run_with = [&](const char* model, const char* effort) {
            const char* args[10];
            u32 n = 0;
            args[n++] = "--sandbox";
            if (model && model[0]) {
                args[n++] = "--model";
                args[n++] = model;
            }
            if (effort && effort[0]) {
                args[n++] = "--effort";
                args[n++] = effort;
            }
            args[n++] = "--disable-slash-commands";
            args[n++] = "--output-format";
            args[n++] = "text";
            args[n++] = print_arg;
            return run_cli(j, l->vendor_exe, dir, args, n, nullptr, nullptr, reply);
        };
        constexpr const char* FAST = "gemini-4-hydrogen";
        ok = run_with(FAST, "low");
        if (!ok && !j->cancel) {
            const char* fb = j->model[0] && strcmp(FAST, j->model) ? j->model : nullptr;
            ok = run_with(fb, nullptr);
        }
    }
    free(print_arg);
    free(prompt);
    free(l);
    return ok;
}

// Replaces the provisional title (memory + file) unless the session was renamed meanwhile.
void apply(TitleJob* j, const char* title) {
    AgentSession* s = j->s;
    AcquireSRWLockExclusive(&s->lock);
    const bool still = !strcmp(s->header.title, j->provisional);
    if (still) str_copy(s->header.title, sizeof(s->header.title), title);
    ReleaseSRWLockExclusive(&s->lock);
    if (!still) return;
    EnterCriticalSection(&s->io_cs);
    char now[sizeof(s->header.title)];
    AcquireSRWLockShared(&s->lock);         // a rename that landed since: the file gets that one
    str_copy(now, sizeof(now), s->header.title);
    ReleaseSRWLockShared(&s->lock);
    session_set_title(s->header.project, s->header.id, now);
    LeaveCriticalSection(&s->io_cs);
    loop_wake(s, true);
}

DWORD WINAPI title_thread(void* p) {
    TitleJob* j = (TitleJob*)p;
    Vec<char> reply = {};
    char replay[8];
    bool ok;
    if (j->account.kind == ACCT_HARNESS && !replay_dir_for(&j->account, replay, sizeof(replay))) {
        switch (j->account.harness) {
            case HARNESS_CLAUDE: ok = ask_claude(j, &reply); break;
            case HARNESS_CODEX: ok = ask_codex(j, &reply); break;
            case HARNESS_AGY: ok = ask_agy(j, &reply); break;
            default: ok = false; break;
        }
    } else {
        const char* fast = title_model(j->account.provider);
        ok = fast[0] && ask_native(j, fast, &reply);
        if (!ok && !j->cancel && j->model[0] && strcmp(fast, j->model)) {      // the account may not offer it
            reply.count = 0;
            ok = ask_native(j, j->model, &reply);
        }
    }
    char title[TITLE_CHARS_MAX * 4 + 8];
    if (ok && !j->cancel && title_clean(reply.data, reply.count, title, sizeof(title))) apply(j, title);
    vec_free(&reply);
    return 0;
}

}  // namespace

void title_start(AgentSession* s, const char* text, const Attachment* att, u32 att_count, const TurnContext* ctx) {
    if (s->ephemeral || s->title_job || s->title_tried) return;
    AcquireSRWLockShared(&s->lock);
    const bool untitled = !s->header.title[0];
    char model[96];
    str_copy(model, sizeof(model), s->settings.model);
    ReleaseSRWLockShared(&s->lock);
    if (!untitled) return;
    s->title_tried = true;
    // Provisional: the first line of the typed text, else the first attachment's name.
    char title[TITLE_CHARS_MAX * 4 + 8] = "";
    const bool typed = title_from_prompt(text, title, sizeof(title)) > 0;
    for (u32 i = 0; !typed && i < att_count && !title[0]; ++i)
        if (att[i].name) title_from_prompt(att[i].name, title, sizeof(title));
    if (!title[0]) return;
    sess_set_title(s, title);
    s->title_auto = true;
    if (!typed || !ctx->ai_title) return;
    TitleJob* j = (TitleJob*)calloc(1, sizeof(TitleJob));
    if (!j) return;
    InitializeCriticalSection(&j->cs);
    j->s = s;
    j->account = ctx->account;
    str_copy(j->model, sizeof(j->model), model);
    str_copy(j->provisional, sizeof(j->provisional), title);
    j->prompt = _strdup(text);
    j->thread = j->prompt ? CreateThread(nullptr, 0, title_thread, j, 0, nullptr) : nullptr;
    if (!j->thread) {
        free_job(j);
        return;
    }
    s->title_job = j;
}

void title_stop(AgentSession* s) {
    TitleJob* j = s->title_job;
    if (!j) return;
    EnterCriticalSection(&j->cs);
    j->cancel = true;
    if (AgentSession* r = j->req) {
        r->cancel = true;
        SetEvent(r->cancel_ev);
        EnterCriticalSection(&r->call_cs);
        if (r->call) http_cancel(r->call);
        LeaveCriticalSection(&r->call_cs);
    }
    if (j->proc_live) proc_kill(&j->proc);
    LeaveCriticalSection(&j->cs);
    WaitForSingleObject(j->thread, INFINITE);
    CloseHandle(j->thread);
    free_job(j);
    s->title_job = nullptr;
}
