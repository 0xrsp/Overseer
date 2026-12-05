// Harness backends (agent/harness.h) end to end through the AgentSession API, against ade-fake-acp launched in
// place of the vendor adapters (harness_set_override): streaming, tool rows, permissions, stop, crash recovery,
// ACP session reuse / load / recap, instructions appended through each channel, settings → config options.
#include "acct/harness_detect.h"
#include "agent/harness.h"
#include "agent/harness_models.h"
#include "zc/proc.h"
#include "zc/str.h"
#include "llm/tool_pair.h"
#include "test.h"
#include "test_loop.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

namespace {

constexpr u32 WAIT_MS = 10000;

bool harness_env(LoopEnv* e, const char* name, u8 harness, const char* fake_args) {
    if (!lenv_init(e, name, false)) return false;
    Account* a = &e->acct;
    a->provider = PROV_HARNESS;
    a->kind = ACCT_HARNESS;
    a->harness = harness;
    a->model[0] = 0;
    if (harness != HARNESS_AGY) snprintf(a->config_dir, sizeof(a->config_dir), "%s\\cfg", e->dir);
    e->ctx.account = *a;
    e->ctx.global_instructions = "Always answer in haiku.";
    e->ctx.project_instructions = "";
    e->st.model[0] = 0;
    char exe[MAX_PATH * 3];
    Vec<char> cmd = {};
    cmdline_arg(&cmd, test_fake_exe("ade-fake-acp.exe", exe, sizeof(exe)));
    if (fake_args && *fake_args) {
        buf_append(&cmd, " ", 1);
        buf_append(&cmd, fake_args, (u32)strlen(fake_args));
    }
    harness_set_override(cmd.data);
    vec_free(&cmd);
    return true;
}

void harness_env_free(LoopEnv* e) {
    harness_set_override(nullptr);
    harness_options_forget(e->acct.id);
    lenv_free(e);
}

bool send_wait(AgentSession* s, LoopEnv* e, const char* text) {
    return sess_send(s, text, nullptr, 0, &e->ctx) && lwait_done(s, WAIT_MS);
}

// Text of the last message.
void last_text(AgentSession* s, Vec<char>* out) {
    const u32 n = lmsg_count(s);
    lmsg_text(s, n ? n - 1 : 0, out);
}

bool live_has(AgentSession* s, const char* needle) {
    sess_lock_read(s);
    const StreamAccum* a = sess_live(s);
    bool found = false;
    for (u32 i = 0; a && i < a->count && !found; ++i) found = a->blocks[i].text.data && strstr(a->blocks[i].text.data, needle);
    sess_unlock_read(s);
    return found;
}

bool wait_live(AgentSession* s, const char* needle) {
    for (u32 t = 0; t < WAIT_MS; t += 5) {
        if (live_has(s, needle)) return true;
        Sleep(5);
    }
    return false;
}

// Waits for a permission prompt whose summary contains `needle`.
bool wait_prompt(AgentSession* s, const char* needle) {
    for (u32 t = 0; t < WAIT_MS; t += 5) {
        sess_lock_read(s);
        const PermissionAsk* a = sess_permission(s);
        const bool found = a && strstr(a->summary, needle);
        sess_unlock_read(s);
        if (found) return true;
        Sleep(5);
    }
    return false;
}

void status_error(AgentSession* s, char* out, u32 cap) {
    sess_lock_read(s);
    str_copy(out, cap, sess_status(s)->error);
    sess_unlock_read(s);
}

}  // namespace

TEST(test_harness_turn, "harness: turn streams text + thought, instructions appended, second turn reuses the ACP session") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-turn", HARNESS_CLAUDE, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(send_wait(s, &e, "hello"));
    char err[1024];
    status_error(s, err, sizeof(err));
    CHECKF(lstate(s) == SS_IDLE, "state %u: %s", lstate(s), err);
    CHECKF(lmsg_count(s) == 2, "%u messages", lmsg_count(s));
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    if (t->msgs.count == 2) {
        const Msg* m = &t->msgs.data[1];
        CHECK(m->role == ROLE_ASSISTANT && m->provider == PROV_HARNESS && m->account == e.acct.id && m->stop == STOP_END);
        CHECKF(!strcmp(tr_s(t, m->model), "m1"), "model %s", tr_s(t, m->model));
        CHECK(m->part_count == 3);
        if (m->part_count == 3) {
            CHECK(tr_part(t, 1, 0)->kind == PART_THINKING && !strcmp(tr_s(t, tr_part(t, 1, 0)->text), "thinking about it"));
            CHECK(tr_part(t, 1, 1)->kind == PART_TEXT && !strcmp(tr_s(t, tr_part(t, 1, 1)->text), "Hello, world"));
            const char* info = tr_s(t, tr_part(t, 1, 2)->text);
            // cwd = project root, instructions in the ACP systemPrompt (append), no MCP servers yet.
            CHECKF(strstr(info, "mcp=0") && strstr(info, "Always answer in haiku.") && strstr(info, e.root), "%s", info);        }
    }
    CHECK(!strcmp(sess_header(s)->title, "hello"));
    sess_unlock_read(s);

    Vec<char> txt = {};
    CHECK(send_wait(s, &e, "info2"));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "sid=sess-1 sessions=1 sysmode=append") && lcontains(&txt, "blocks=1 "), "%s", txt.data);
    CHECKF(lcontains(&txt, "# Instructions from Overseer") && lcontains(&txt, "metaappend= "), "%s", txt.data);
    char cfg[1100];
    snprintf(cfg, sizeof(cfg), "cfgdir=%s\\cfg", e.dir);
    CHECKF(lcontains(&txt, cfg), "%s", txt.data);

    // What the agent advertised is cached for the composer.
    HarnessOptions* o = (HarnessOptions*)calloc(1, sizeof(HarnessOptions));
    CHECK(harness_options(e.acct.id, o));
    CHECK(o->harness == HARNESS_CLAUDE && !strcmp(o->agent_name, "Fake agent") && !strcmp(o->agent_version, "9.9"));
    CHECK(o->model_count == 2 && !strcmp(o->models[1].id, "m2") && !strcmp(o->model, "m1"));
    CHECK(o->mode_count == 2 && !strcmp(o->modes[1].id, "code") && o->effort_count == 0);
    free(o);
    HarnessRunInfo ri;
    harness_run_info(HARNESS_CLAUDE, &ri);
    CHECK(!strcmp(ri.agent_version, "9.9") && !ri.last_error[0]);
    sess_close(s);
    vec_free(&txt);
    harness_env_free(&e);
}

TEST(test_harness_tools, "harness: tool rows, permission round trip, checkpointed edit, deny") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-tools", HARNESS_CLAUDE, nullptr));
    CHECK(lenv_write(&e, "in.txt", "line one\nline two\nline three\n"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    char rd[1100], prompt[2400];
    snprintf(rd, sizeof(rd), "%s\\in.txt", e.root);
    snprintf(prompt, sizeof(prompt), "files %s %s", rd, rd);
    CHECK(sess_send(s, prompt, nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION, WAIT_MS));
    sess_lock_read(s);
    const PermissionAsk* a = sess_permission(s);
    CHECK(a != nullptr);
    if (a) {
        CHECKF(strstr(a->summary, "Read and write") && strstr(a->summary, "in.txt"), "%s", a->summary);
        CHECK(!strcmp(a->tool, "edit") && strstr(a->why, "Claude Code"));
    }
    sess_unlock_read(s);
    sess_answer_permission(s, PANS_ALLOW, nullptr);
    CHECK(lwait_done(s, WAIT_MS));
    CHECK(lstate(s) == SS_IDLE);
    Vec<char> txt = {};
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "read=line two\n|write=ok"), "%s", txt.data);
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    const u32 m = t->msgs.count - 1;
    u32 calls = 0, results = 0;
    for (u32 i = 0; i < t->msgs.data[m].part_count; ++i) {
        const Part* p = tr_part(t, m, i);
        if (p->kind == PART_TOOL_CALL) {
            ++calls;
            CHECK((p->flags & PF_SERVER_TOOL) && p->provider == PROV_HARNESS && !strcmp(tr_s(t, p->id), "call-1"));
            CHECK(!strcmp(tr_s(t, p->name), "Read and write") && strstr(tr_s(t, p->args), "\"read\":"));
        } else if (p->kind == PART_TOOL_RESULT) {
            ++results;
            CHECK((p->flags & PF_SERVER_TOOL) && !(p->flags & PF_ERROR) && !strcmp(tr_s(t, p->id), "call-1"));
            CHECKF(strstr(tr_s(t, p->text), "line two") && strstr(tr_s(t, p->text), "Created"), "%s", tr_s(t, p->text));
        }
    }
    CHECK(calls == 1 && results == 1);
    // Text after the tool row is its own part, after the rows.
    CHECK(tr_part(t, m, t->msgs.data[m].part_count - 1)->kind == PART_TEXT);
    sess_unlock_read(s);
    // The file the agent edited (inside the project) is in the Changes panel with its old content.
    char now[256];
    CHECK(lenv_read(&e, "in.txt", now, sizeof(now)) && !strcmp(now, "written by fake\nline 2\n"));
    Vec<char> files = {}, orig = {};
    CHECK(sess_changed_files(s, &files) == 1 && files.data && !_stricmp(files.data, rd));
    bool existed = false;
    CHECK(sess_original(s, rd, &orig, &existed) && existed && orig.count && !memcmp(orig.data, "line one\nline two", 17));

    // Denied.
    snprintf(prompt, sizeof(prompt), "files %s %s\\other.txt", rd, e.root);
    CHECK(sess_send(s, prompt, nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION, WAIT_MS));
    sess_answer_permission(s, PANS_DENY, "no");
    CHECK(lwait_done(s, WAIT_MS));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "denied"), "%s", txt.data);
    CHECK(!lenv_read(&e, "other.txt", now, sizeof(now)));
    sess_close(s);
    vec_free(&txt);
    vec_free(&files);
    vec_free(&orig);
    harness_env_free(&e);
}

TEST(test_harness_tool_status, "harness: a tool's result stays open until completed; call + result pair in one message") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-toolst", HARNESS_CLAUDE, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(sess_send(s, "grep 400", nullptr, 0, &e.ctx));
    CHECK(wait_live(s, "src/a.cpp:12"));
    sess_lock_read(s);
    const StreamAccum* a = sess_live(s);
    u32 open_results = 0, calls = 0;
    for (u32 i = 0; a && i < a->count; ++i) {
        const StreamBlock* b = &a->blocks[i];
        if (b->kind == PART_TOOL_RESULT && !strcmp(b->id, "toolu_g1") && b->open) ++open_results;
        if (b->kind == PART_TOOL_CALL && !strcmp(b->id, "toolu_g1")) ++calls;
    }
    CHECK(open_results == 1 && calls == 1);     // in_progress: the row keeps spinning, output so far shown
    sess_unlock_read(s);
    CHECK(lwait_done(s, WAIT_MS));
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    const u32 m = t->msgs.count - 1;
    const Msg* msg = &t->msgs.data[m];
    ToolPairPart in[16];
    u32 pair[16], n = 0, call = ~0u, res = ~0u;
    for (u32 i = 0; i < msg->part_count && n < 16; ++i, ++n) {
        const Part* p = tr_part(t, m, i);
        in[n] = ToolPairPart{ p->kind, tr_s(t, p->id) };
        if (p->kind == PART_TOOL_CALL) call = i;
        if (p->kind == PART_TOOL_RESULT) {
            res = i;
            CHECK(!(p->flags & (PF_PARTIAL | PF_ERROR)));
            CHECKF(strstr(tr_s(t, p->text), "b.cpp:40"), "%s", tr_s(t, p->text));
        }
    }
    tool_pair(in, n, pair);
    CHECK(call != ~0u && res != ~0u && pair[call] == res && pair[res] == call);
    sess_unlock_read(s);
    sess_close(s);
    harness_env_free(&e);
}

TEST(test_harness_stop, "harness: stop → session/cancel (streaming and while a permission prompt is open)") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-stop", HARNESS_CODEX, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(sess_send(s, "wait", nullptr, 0, &e.ctx));
    CHECK(wait_live(s, "waiting"));
    const DWORD t0 = GetTickCount();
    sess_stop(s);
    CHECK(lwait_done(s, WAIT_MS));
    CHECKF(GetTickCount() - t0 < 3000, "%lu ms", GetTickCount() - t0);
    CHECK(lstate(s) == SS_IDLE);
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    CHECK(t->msgs.count == 2 && t->msgs.data[1].stop == STOP_CANCELLED);
    sess_unlock_read(s);
    Vec<char> txt = {};
    last_text(s, &txt);
    CHECK(lcontains(&txt, "waiting"));

    CHECK(sess_send(s, "permwait", nullptr, 0, &e.ctx));
    CHECK(lwait_state(s, SS_PERMISSION, WAIT_MS));
    sess_stop(s);
    CHECK(lwait_done(s, WAIT_MS));
    CHECK(lstate(s) == SS_IDLE);

    // Same agent, same ACP session afterwards.
    CHECK(send_wait(s, &e, "info2"));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "sid=sess-1 sessions=1"), "%s", txt.data);
    char cfg[1100];
    snprintf(cfg, sizeof(cfg), "cfgdir=%s\\cfg", e.dir);
    CHECKF(lcontains(&txt, cfg), "%s", txt.data);
    sess_close(s);
    vec_free(&txt);
    harness_env_free(&e);
}

TEST(test_harness_crash, "harness: agent crash → SS_ERROR with stderr, next turn restarts and loads the ACP session") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-crash", HARNESS_CLAUDE, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(send_wait(s, &e, "hello"));
    CHECK(send_wait(s, &e, "crash"));
    CHECK(lstate(s) == SS_ERROR);
    char err[1024];
    status_error(s, err, sizeof(err));
    CHECKF(strstr(err, "Claude Code") && strstr(err, "fake-acp: crashing"), "%s", err);
    HarnessRunInfo ri;
    harness_run_info(HARNESS_CLAUDE, &ri);
    CHECK(strstr(ri.last_error, "crashing") != nullptr);
    CHECK(send_wait(s, &e, "info2"));
    status_error(s, err, sizeof(err));
    CHECKF(lstate(s) == SS_IDLE, "%s", err);
    Vec<char> txt = {};
    last_text(s, &txt);
    // A new process (no session/new: sessions=0) continued sess-1 through session/load, so no recap block.
    CHECKF(lcontains(&txt, "sid=sess-1 sessions=0") && lcontains(&txt, "blocks=1 "), "%s", txt.data);
    // The load replay ("earlier answer") isn't added to the transcript.
    bool replayed = false;
    for (u32 m = 0; m < lmsg_count(s); ++m) {
        lmsg_text(s, m, &txt);
        replayed |= lcontains(&txt, "earlier answer");
    }
    CHECK(!replayed);
    sess_close(s);
    vec_free(&txt);
    harness_env_free(&e);
}

TEST(test_harness_reopen, "harness: reopened session loads its ACP session; without load support a recap goes first") {
    for (u32 pass = 0; pass < 2; ++pass) {
        LoopEnv e;
        CHECK(harness_env(&e, pass ? "h-reopen-noload" : "h-reopen", HARNESS_CLAUDE, pass ? "--no-load" : nullptr));
        AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
        CHECK(s);
        if (!s) return;
        CHECK(send_wait(s, &e, "hello"));
        char id[SESSION_ID_CAP];
        str_copy(id, sizeof(id), sess_header(s)->id);
        sess_close(s);
        s = sess_open(LOOP_PROJECT, id);
        CHECK(s);
        if (!s) return;
        CHECK(send_wait(s, &e, "info2"));
        Vec<char> txt = {};
        last_text(s, &txt);
        if (!pass) {
            CHECKF(lcontains(&txt, "sid=sess-1 sessions=0") && lcontains(&txt, "blocks=1 "), "%s", txt.data);
        } else {
            CHECKF(lcontains(&txt, "sessions=1") && lcontains(&txt, "blocks=2 first=<conversation-so-far>"), "%s", txt.data);
        }
        sess_close(s);
        vec_free(&txt);
        harness_env_free(&e);
    }
}

TEST(test_harness_release, "harness: an idle agent is released and loaded again at the next turn; one running a shell is kept") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-release", HARNESS_CLAUDE, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(!sess_release_agent(s, 0));               // no agent yet
    CHECK(send_wait(s, &e, "hello"));
    CHECK(!sess_release_agent(s, 60000));           // active just now
    CHECK(sess_release_agent(s, 0));
    CHECK(!sess_release_agent(s, 0));               // queued / done: not again right away
    CHECK(send_wait(s, &e, "info2"));
    CHECK(lstate(s) == SS_IDLE);
    Vec<char> txt = {};
    last_text(s, &txt);
    // A new process continued sess-1 through session/load.
    CHECKF(lcontains(&txt, "sid=sess-1 sessions=0"), "%s", txt.data);
    sess_close(s);

    // A "shell" left running in the background (ping, copied as sh.exe) keeps the agent.
    char sys[MAX_PATH], ping[MAX_PATH + 32], sh[1100], line[1300];
    GetSystemDirectoryA(sys, sizeof(sys));
    snprintf(ping, sizeof(ping), "%s\\PING.EXE", sys);
    snprintf(sh, sizeof(sh), "%s\\sh.exe", e.dir);
    CHECK(CopyFileA(ping, sh, FALSE));
    snprintf(line, sizeof(line), "background \"%s\" -n 30 127.0.0.1", sh);
    s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(send_wait(s, &e, line));
    CHECK(sess_release_agent(s, 0));
    CHECK(send_wait(s, &e, "info2"));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "sessions=1"), "%s", txt.data);     // the same process: no session/load
    sess_close(s);                                              // ends the job, the "shell" too
    harness_env_free(&e);

    // An agent that can't load sessions would go on from a recap only: kept too.
    CHECK(harness_env(&e, "h-release-noload", HARNESS_CLAUDE, "--no-load"));
    s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(send_wait(s, &e, "hello"));
    CHECK(sess_release_agent(s, 0));
    CHECK(send_wait(s, &e, "info2"));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "sessions=1 ") && !lcontains(&txt, "conversation-so-far"), "%s", txt.data);
    sess_close(s);
    vec_free(&txt);
    harness_env_free(&e);
}

TEST(test_harness_channels,"harness: instructions without systemPrompt: Claude _meta, Codex CODEX_CONFIG, Antigravity first message") {
    struct Case { u8 harness; const char* name; } cases[] = {
        { HARNESS_CLAUDE, "h-ch-claude" }, { HARNESS_CODEX, "h-ch-codex" }, { HARNESS_AGY, "h-ch-agy" } };
    for (const Case& k : cases) {
        LoopEnv e;
        CHECK(harness_env(&e, k.name, k.harness, "--no-sysprompt"));
        AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
        CHECK(s);
        if (!s) return;
        Vec<char> txt = {};
        CHECK(send_wait(s, &e, "info2"));
        last_text(s, &txt);
        CHECKF(lcontains(&txt, "sysmode= sys= "), "%s", txt.data);       // never the systemPrompt field
        if (k.harness == HARNESS_CLAUDE) {
            CHECKF(lcontains(&txt, "metaappend=# Instructions from Overseer") && lcontains(&txt, "blocks=1 "), "%s", txt.data);
        } else if (k.harness == HARNESS_CODEX) {
            CHECKF(lcontains(&txt, "codexcfg={\"developer_instructions\":\"# Instructions from Overseer") && lcontains(&txt, "blocks=1 "),
                   "%s", txt.data);
        } else {
            CHECKF(lcontains(&txt, "blocks=2 first=<instructions>") && lcontains(&txt, "cfgdir= "), "%s", txt.data);
            // Only the first prompt of the ACP session carries them.
            CHECK(send_wait(s, &e, "info2"));
            last_text(s, &txt);
            CHECKF(lcontains(&txt, "blocks=1 "), "%s", txt.data);
        }
        sess_close(s);
        vec_free(&txt);
        harness_env_free(&e);
    }
}

TEST(test_harness_settings, "harness: model / mode settings → config options, plan → todos, cost, pause stop") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-settings", HARNESS_CLAUDE, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(send_wait(s, &e, "hello"));
    SessionSettings st = sess_settings(s);
    str_copy(st.model, sizeof(st.model), "m2");
    st.mode = PERM_AUTO_EDIT;           // → "code" (the fake's modes: ask / code)
    sess_set_settings(s, &st);
    CHECK(send_wait(s, &e, "extras"));
    HarnessOptions* o = (HarnessOptions*)calloc(1, sizeof(HarnessOptions));
    CHECK(harness_options(e.acct.id, o) && !strcmp(o->model, "m2") && !strcmp(o->mode, "code"));
    free(o);
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    const Msg* m = &t->msgs.data[t->msgs.count - 1];
    CHECK(m->stop == STOP_PAUSE);
    CHECK(!strcmp(tr_s(t, m->model), "m2"));
    const TodoList* todos = sess_todos(s);
    CHECK(todos->count == 2 && !strcmp(todos->items[0].content, "Step one") && todos->items[0].status == TODO_COMPLETED &&
          todos->items[1].status == TODO_PENDING);
    CHECKF(sess_status(s)->cost_micro_usd == 45000, "%llu", (unsigned long long)sess_status(s)->cost_micro_usd);
    sess_unlock_read(s);
    sess_close(s);
    harness_env_free(&e);
}

TEST(test_harness_mode_switch, "harness: a mode switched mid-turn reaches the agent; Full answers the prompts") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-modesw", HARNESS_CLAUDE, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    Vec<char> txt = {};
    // Auto-edit while the first prompt shows: it stays, and the agent is in "code" before it gets the answer.
    CHECK(sess_send(s, "perm2", nullptr, 0, &e.ctx));
    CHECK(wait_prompt(s, "First"));
    SessionSettings st = sess_settings(s);
    st.mode = PERM_AUTO_EDIT;
    sess_set_settings(s, &st);
    Sleep(150);
    CHECK(lstate(s) == SS_PERMISSION);
    sess_answer_permission(s, PANS_ALLOW, nullptr);
    CHECK(wait_prompt(s, "Second"));
    sess_answer_permission(s, PANS_ALLOW, nullptr);
    CHECK(lwait_done(s, WAIT_MS));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "first=allow mode=code second=allow"), "%s", txt.data);

    // Full while a prompt shows: that one and the turn's next one are allowed without asking (the fake has no
    // full-access mode, so the agent itself keeps asking).
    st.mode = PERM_ASK;
    sess_set_settings(s, &st);
    CHECK(sess_send(s, "perm2", nullptr, 0, &e.ctx));
    CHECK(wait_prompt(s, "First"));
    st.mode = PERM_FULL;
    sess_set_settings(s, &st);
    CHECK(lwait_done(s, WAIT_MS));
    CHECK(lstate(s) == SS_IDLE);
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "first=allow mode=ask second=allow"), "%s", txt.data);
    sess_close(s);
    vec_free(&txt);
    harness_env_free(&e);
}

TEST(test_harness_auth, "harness: agent requiring a login → clear sign-in error; missing command → setup error") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-auth", HARNESS_CODEX, "--auth"));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(send_wait(s, &e, "hello"));
    CHECK(lstate(s) == SS_ERROR);
    char err[1024];
    status_error(s, err, sizeof(err));
    CHECKF(strstr(err, "Sign in with Codex first: Accounts"), "%s", err);
    CHECK(lmsg_count(s) == 1);
    // A command that doesn't start.
    harness_set_override("\"C:\\nonexistent-dir\\no-agent.exe\"");
    CHECK(send_wait(s, &e, "hello"));
    CHECK(lstate(s) == SS_ERROR);
    status_error(s, err, sizeof(err));
    CHECKF(strstr(err, "Couldn't start Codex"), "%s", err);
    sess_close(s);
    harness_env_free(&e);
}

TEST(test_harness_pure, "harness: version numbers, effort names, options from session/new") {
    CHECK(harness_version_number("2.1.322 (Claude Code)") < harness_version_number("2.1.328"));
    CHECK(harness_version_number("claude 2.10.1") > harness_version_number("2.9.999"));
    CHECK(harness_version_number("codex-cli 0.98") == harness_version_number("0.98.0"));
    CHECK(harness_version_number("") == 0 && harness_version_number("nope") == 0);
    CHECK(harness_effort_from_value("Extra") == EFF_XHIGH && harness_effort_from_value("xhigh") == EFF_XHIGH);
    CHECK(harness_effort_from_value("LOW") == EFF_LOW && harness_effort_from_value("turbo") == EFF_DEFAULT);

    AcpSessionInfo* in = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    in->has_config = true;
    AcpConfig* c = &in->config;
    const char* levels[][2] = { { "low", "Low" }, { "medium", "Medium" }, { "high", "High" }, { "extra", "Extra" }, { "max", "Max" } };
    AcpConfigOption* lv = &c->options[c->count++];
    str_copy(lv->id, sizeof(lv->id), "thinking");
    str_copy(lv->category, sizeof(lv->category), "thought_level");
    str_copy(lv->type, sizeof(lv->type), "select");
    str_copy(lv->current, sizeof(lv->current), "high");
    lv->first_value = c->value_count;
    for (auto& l : levels) {
        AcpSelectValue* v = &c->values[c->value_count++];
        str_copy(v->value, sizeof(v->value), l[0]);
        str_copy(v->name, sizeof(v->name), l[1]);
        ++lv->value_count;
    }
    in->has_models = true;
    in->models.count = 1;
    str_copy(in->models.models[0].id, sizeof(in->models.models[0].id), "gemini-4-pro");
    str_copy(in->models.current, sizeof(in->models.current), "gemini-4-pro");
    HarnessOptions* o = (HarnessOptions*)calloc(1, sizeof(HarnessOptions));
    hmodels_from_session(nullptr, in, o);
    CHECK(o->model_count == 1 && !strcmp(o->models[0].name, "gemini-4-pro") && !strcmp(o->model, "gemini-4-pro"));
    CHECK(o->effort_count == 5 && !strcmp(o->effort, "high"));
    CHECK(o->effort_mask == (u8)((1u << EFF_LOW) | (1u << EFF_MEDIUM) | (1u << EFF_HIGH) | (1u << EFF_XHIGH) | (1u << EFF_MAX)));
    CHECK(harness_effort_value(o, EFF_XHIGH) && !strcmp(harness_effort_value(o, EFF_XHIGH), "extra"));
    CHECK(harness_effort_value(o, EFF_MINIMAL) == nullptr);
    free(o);
    free(in);
}

TEST(test_harness_pr_ci, "harness: a pull request the agent opened is watched; its CI result is a prompt of its own") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-prci", HARNESS_CLAUDE, nullptr));
    e.ctx.watch_ci = true;
    char gh[MAX_PATH * 3];
    prwatch_set_gh(test_fake_exe("ade-fake-gh.exe", gh, sizeof(gh)), 200);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", "{\"state\":\"OPEN\",\"headRefOid\":\"beef\",\"statusCheckRollup\":["
                                               "{\"__typename\":\"StatusContext\",\"context\":\"ci\",\"state\":\"SUCCESS\"}]}");
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (s) {
        CHECK(send_wait(s, &e, "prcreate"));
        PrWatch w[PRWATCH_MAX];
        CHECK(sess_pr_list(s, w, PRWATCH_MAX, nullptr) == 1 && w[0].ref.number == 11);
        // The poll finds the check passed: the app prompts the agent, which echoes the summary line.
        Vec<char> text = {};
        bool heard = false;
        for (u32 t = 0; t < WAIT_MS && !heard; t += 20) {
            Sleep(20);
            if (sess_busy(s) || lmsg_count(s) < 4) continue;
            last_text(s, &text);
            heard = lcontains(&text, "ci-heard: Pull request #11 (acme/widgets): its check passed");
        }
        CHECKF(heard, "last message: %s", text.data ? text.data : "");
        lmsg_text(s, 2, &text);
        CHECK(lcontains(&text, "[CI update from the app") && lcontains(&text, "whether to merge"));
        vec_free(&text);
        sess_close(s);
    }
    prwatch_set_gh(nullptr);
    SetEnvironmentVariableA("ADE_FAKE_GH_OUT", nullptr);
    harness_env_free(&e);
}

TEST(test_harness_instr_note, "harness: changed instructions → a note to the running agent, none to a restarted one") {
    LoopEnv e;
    CHECK(harness_env(&e, "h-instr", HARNESS_CLAUDE, nullptr));
    AgentSession* s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    Vec<char> txt = {};
    CHECK(send_wait(s, &e, "hello"));
    e.ctx.global_instructions = "Rule B.";
    CHECK(send_wait(s, &e, "info2"));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "blocks=2 first=[Note from the app") && lcontains(&txt, "sessions=1 "), "%s", txt.data);
    sess_lock_read(s);
    const Transcript* t = sess_transcript(s);
    CHECK(t->msgs.count == 4 && tr_part(t, 2, 0)->flags & PF_APP_NOTE);
    sess_unlock_read(s);
    CHECK(send_wait(s, &e, "info2"));               // told once
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "blocks=1 "), "%s", txt.data);
    // A restarted agent (session/load) starts with the current instructions: no note.
    CHECK(sess_release_agent(s, 0));
    e.ctx.global_instructions = "Rule C.";
    CHECK(send_wait(s, &e, "info2"));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "sessions=0 ") && lcontains(&txt, "blocks=1 ") && lcontains(&txt, "Rule C."), "%s", txt.data);
    sess_close(s);
    harness_env_free(&e);

    // Antigravity (instructions only in a first prompt): a loaded session gets the current ones again.
    CHECK(harness_env(&e, "h-instr-agy", HARNESS_AGY, "--no-sysprompt"));
    s = sess_create(LOOP_PROJECT, &e.st);
    CHECK(s);
    if (!s) return;
    CHECK(send_wait(s, &e, "hello"));
    CHECK(sess_release_agent(s, 0));
    e.ctx.global_instructions = "Rule D.";
    CHECK(send_wait(s, &e, "info2"));
    last_text(s, &txt);
    CHECKF(lcontains(&txt, "sessions=0 ") && lcontains(&txt, "blocks=2 first=<instructions>"), "%s", txt.data);
    sess_close(s);
    vec_free(&txt);
    harness_env_free(&e);
}
