// ACP client against ade-fake-acp: initialize / auth, session/new (modes, config options, models, MCP servers,
// system prompt), updates in order, permission round trip, fs read / write inside the cwd and refused outside,
// cancel (plain and with a pending permission), extra update kinds, load replay, crash, version mismatch, and the
// llm/stream.h adapter.
#include "acp/acp.h"
#include "zc/proc.h"
#include "zc/json.h"
#include "test.h"
#include <stdarg.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

const char* test_fake_exe(const char* name, char* buf, u32 cap);   // test_mcp_stdio.cpp

namespace {

struct Rec {
    SRWLOCK lock;
    bool read_only;             // AcpEvents.may_write answers false (plan mode)
    char log[8192];             // one line per update: "<kind>:<detail>"
    u32 updates;
    u64 perm_token;
    char perm_session[64];
    char perm_tool[64];
    u32 perm_options;
    u8 perm_kind0;
    HANDLE perm_ev;             // auto-reset
    const char* answer;         // auto-answer with this option id ("" = leave open)
    AcpClient* client;
    u32 perm_cancelled;
    char written[1024];
    HANDLE closed_ev;
    char closed_why[256];
    // last decoded structures
    char plan0[64];
    u32 plan_count;
    char cmd0[64], cmd0_hint[64];
    u32 cmd_count;
    char mode[32];
    u64 used, size;
    f64 cost;
    char currency[8];
    char title[64];
    char cfg_model[32];
    u32 cfg_count;
    char tool_title[64];
    u8 tool_kind;
    char raw_in[256];
    char loc0[256];
    u32 loc0_line;
    u8 final_status;
    bool diff_new_file;
    char diff_path[256];
    AcpStreamState stream;
    StreamAccum* accum;
};

void add_log(Rec* r, const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    strncat_s(r->log, line, _TRUNCATE);
    strncat_s(r->log, "\n", _TRUNCATE);
}

void on_update(void* user, const AcpUpdate* u) {
    Rec* r = (Rec*)user;
    AcquireSRWLockExclusive(&r->lock);
    ++r->updates;
    switch (u->kind) {
        case ACP_UPD_USER_CHUNK: add_log(r, "user:%s", u->content.text); break;
        case ACP_UPD_AGENT_CHUNK: add_log(r, "agent:%s:%s", u->message_id, u->content.text); break;
        case ACP_UPD_THOUGHT_CHUNK: add_log(r, "thought:%s", u->content.text); break;
        case ACP_UPD_TOOL_CALL:
            add_log(r, "tool_call:%s", u->tool.id);
            strncpy_s(r->tool_title, u->tool.title, _TRUNCATE);
            r->tool_kind = u->tool.kind;
            if (u->tool.raw_input) snprintf(r->raw_in, sizeof(r->raw_in), "%.*s", (int)u->tool.raw_input_len, u->tool.raw_input);
            if (u->tool.location_count) {
                strncpy_s(r->loc0, u->tool.locations[0].path, _TRUNCATE);
                r->loc0_line = u->tool.locations[0].line;
            }
            break;
        case ACP_UPD_TOOL_CALL_UPDATE:
            add_log(r, "tool_update:%s:%u", u->tool.id, u->tool.has_status ? u->tool.status : 99);
            if (u->tool.has_status) r->final_status = u->tool.status;
            for (u32 i = 0; i < u->tool.content_count; ++i)
                if (u->tool.content[i].type == ACP_TC_DIFF) {
                    r->diff_new_file = u->tool.content[i].old_text == nullptr;
                    strncpy_s(r->diff_path, u->tool.content[i].path, _TRUNCATE);
                }
            break;
        case ACP_UPD_PLAN:
            r->plan_count = u->plan_count;
            if (u->plan_count) strncpy_s(r->plan0, u->plan[0].content, _TRUNCATE);
            add_log(r, "plan:%u", u->plan_count);
            break;
        case ACP_UPD_COMMANDS:
            r->cmd_count = u->command_count;
            if (u->command_count) {
                strncpy_s(r->cmd0, u->commands[0].name, _TRUNCATE);
                strncpy_s(r->cmd0_hint, u->commands[0].hint, _TRUNCATE);
            }
            add_log(r, "commands:%u", u->command_count);
            break;
        case ACP_UPD_MODE:
            strncpy_s(r->mode, u->mode_id, _TRUNCATE);
            add_log(r, "mode:%s", u->mode_id);
            break;
        case ACP_UPD_CONFIG:
            r->cfg_count = u->config->count;
            for (u32 i = 0; i < u->config->count; ++i)
                if (!strcmp(u->config->options[i].id, "model")) strncpy_s(r->cfg_model, u->config->options[i].current, _TRUNCATE);
            add_log(r, "config:%u", u->config->count);
            break;
        case ACP_UPD_USAGE:
            r->used = u->used;
            r->size = u->size;
            r->cost = u->cost;
            if (u->currency) strncpy_s(r->currency, u->currency, _TRUNCATE);
            add_log(r, "usage");
            break;
        case ACP_UPD_SESSION_INFO:
            strncpy_s(r->title, u->title, _TRUNCATE);
            add_log(r, "info:%s", u->title);
            break;
    }
    if (r->accum) {
        const StreamSink sink = accum_sink(r->accum);
        acp_update_to_stream(&r->stream, u, &sink);
    }
    ReleaseSRWLockExclusive(&r->lock);
}

void on_permission(void* user, const AcpPermissionRequest* req) {
    Rec* r = (Rec*)user;
    AcquireSRWLockExclusive(&r->lock);
    r->perm_token = req->token;
    strncpy_s(r->perm_session, req->session_id, _TRUNCATE);
    strncpy_s(r->perm_tool, req->tool.id, _TRUNCATE);
    r->perm_options = req->option_count;
    r->perm_kind0 = req->option_count ? req->options[0].kind : 99;
    add_log(r, "permission:%s", req->tool.id);
    const char* answer = r->answer;
    ReleaseSRWLockExclusive(&r->lock);
    SetEvent(r->perm_ev);
    if (answer && *answer) acp_permission_respond(r->client, req->token, answer);     // answering from the callback is fine too
}

void on_perm_cancelled(void* user, u64) {
    InterlockedIncrement((volatile LONG*)&((Rec*)user)->perm_cancelled);
}

void on_written(void* user, const char* path) {
    Rec* r = (Rec*)user;
    AcquireSRWLockExclusive(&r->lock);
    strncpy_s(r->written, path, _TRUNCATE);
    ReleaseSRWLockExclusive(&r->lock);
}

void on_closed(void* user, const char* why) {
    Rec* r = (Rec*)user;
    strncpy_s(r->closed_why, why, _TRUNCATE);
    SetEvent(r->closed_ev);
}

void rec_init(Rec* r) {
    memset(r, 0, sizeof(*r));
    InitializeSRWLock(&r->lock);
    r->perm_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    r->closed_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    acp_stream_init(&r->stream);
}

void rec_free(Rec* r) {
    CloseHandle(r->perm_ev);
    CloseHandle(r->closed_ev);
}

AcpClient* start(Rec* r, const char* extra, const char* root, char* err, u32 cap, const char* ro_root = nullptr) {
    char exe[MAX_PATH * 3];
    Vec<char> cmd = {};
    cmdline_arg(&cmd, test_fake_exe("ade-fake-acp.exe", exe, sizeof(exe)));
    if (extra) {
        buf_append(&cmd, " ", 1);
        buf_append(&cmd, extra, (u32)strlen(extra));
    }
    AcpOpts o = {};
    o.cmdline = cmd.data;
    o.roots = root ? &root : nullptr;
    o.root_count = root ? 1 : 0;
    o.ro_roots = ro_root ? &ro_root : nullptr;
    o.ro_root_count = ro_root ? 1 : 0;
    o.start_timeout_ms = 10000;
    o.request_timeout_ms = 10000;
    o.events = AcpEvents{ r, on_update, on_permission, on_perm_cancelled, on_written, on_closed,
                          [](void* u) { return !((Rec*)u)->read_only; } };
    AcpClient* c = acp_start(&o, err, cap);
    vec_free(&cmd);
    r->client = c;
    return c;
}

AcpBlock text_block(const char* t) {
    AcpBlock b = {};
    b.type = ACP_TEXT;
    b.text = t;
    return b;
}

void make_dir(const char* d8) {
    wchar_t w[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, d8, -1, w, MAX_PATH);
    CreateDirectoryW(w, nullptr);
}

void write_file(const char* p8, const char* text) {
    wchar_t w[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, p8, -1, w, MAX_PATH);
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD put = 0;
    WriteFile(h, text, (DWORD)strlen(text), &put, nullptr);
    CloseHandle(h);
}

}  // namespace

TEST(test_acp_session, "acp: initialize, auth, session/new (modes, config, models, MCP servers), hello turn") {
    Rec r;
    rec_init(&r);
    char err[512], cwd[MAX_PATH * 3];
    test_temp_path8("acp-proj", cwd, sizeof(cwd));
    make_dir(cwd);
    AcpClient* c = start(&r, nullptr, nullptr, err, sizeof(err));
    CHECKF(c != nullptr, "start: %s", err);
    if (!c) return;
    const AcpAgentInfo* a = acp_agent_info(c);
    CHECK(a->protocol_version == 1 && !strcmp(a->name, "fake-acp") && !strcmp(a->version, "9.9"));
    CHECK(a->load_session && a->prompt_image && a->prompt_embedded && !a->prompt_audio && a->mcp_http && !a->mcp_sse);
    CHECK(a->additional_dirs && a->system_prompt && !a->system_prompt_override && a->close_session && !a->resume_session);
    CHECK(a->auth_count == 2 && !strcmp(a->auth[0].id, "fake-login") && !strcmp(a->auth[0].type, "agent") && !strcmp(a->auth[1].type, "terminal"));
    CHECK(a->auth_count == 2 && !strcmp(a->auth[1].args, "--login\n"));
    CHECK(acp_authenticate(c, "fake-login", err, sizeof(err)));
    CHECK(!acp_authenticate(c, "nope", err, sizeof(err)) && strstr(err, "unknown auth method"));

    const char* args[] = { "--stdio" };
    const char* env[] = { "TOKEN=abc" };
    const char* hdrs[] = { "Authorization: Bearer x" };
    AcpMcpServer mcp[2] = {};
    mcp[0].name = "ade";
    mcp[0].command = "C:\\bin\\ade.exe";
    mcp[0].args = args;
    mcp[0].arg_count = 1;
    mcp[0].env = env;
    mcp[0].env_count = 1;
    mcp[1].http = true;
    mcp[1].name = "remote";
    mcp[1].url = "https://example.invalid/mcp";
    mcp[1].headers = hdrs;
    mcp[1].header_count = 1;
    const char* dirs[] = { "C:\\shared" };
    AcpSessionParams sp = {};
    sp.cwd = cwd;
    sp.mcp = mcp;
    sp.mcp_count = 2;
    sp.extra_dirs = dirs;
    sp.extra_dir_count = 1;
    sp.system_prompt = "Be brief.";
    sp.meta_json = "{\"tag\":\"t1\"}";
    AcpSessionInfo* s = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    CHECKF(acp_session_new(c, &sp, s, err, sizeof(err)), "new: %s", err);
    CHECK(!strcmp(s->session_id, "sess-1"));
    CHECK(s->has_modes && s->modes.count == 2 && !strcmp(s->modes.current, "ask") && !strcmp(s->modes.modes[0].description, "Asks first"));
    CHECK(s->has_models && s->models.count == 2 && !strcmp(s->models.current, "m1"));
    CHECK(s->has_config && s->config.count == 3);      // the unknown "slider" type is skipped
    const AcpConfigOption* model = &s->config.options[1];
    CHECK(!strcmp(model->id, "model") && !strcmp(model->category, "model") && model->value_count == 2);
    CHECK(!strcmp(s->config.values[model->first_value + 1].value, "m2") && !strcmp(s->config.values[model->first_value + 1].group, "big"));
    CHECK(!strcmp(s->config.options[2].type, "boolean") && !s->config.options[2].current_bool);

    u8 stop = 99;
    AcpBlock hello = text_block("hello");
    StreamAccum* acc = (StreamAccum*)calloc(1, sizeof(StreamAccum));
    accum_init(acc);
    r.accum = acc;
    CHECKF(acp_prompt(c, s->session_id, &hello, 1, &stop, err, sizeof(err)), "prompt: %s", err);
    CHECK(stop == ACP_STOP_END_TURN);
    AcquireSRWLockExclusive(&r.lock);
    StreamSink sink = { acc, [](void* x, const StreamEvent* e) { accum_on_event((StreamAccum*)x, e); } };
    acp_stream_finish(&r.stream, stop, nullptr, &sink);
    r.accum = nullptr;
    ReleaseSRWLockExclusive(&r.lock);
    // Updates arrive in order: commands (after session/new), thought, two chunks of m1, the info chunk.
    const char* want = "commands:2\nthought:thinking about it\nagent:m1:Hello\nagent:m1:, world\n";
    CHECKF(!strncmp(r.log, want, strlen(want)), "log:\n%s", r.log);
    CHECK(!strcmp(r.cmd0, "review") && !strcmp(r.cmd0_hint, "what to review"));
    // What session/new carried (the fake reports it back).
    char expect[1024];
    snprintf(expect, sizeof(expect), "agent:m3:[cwd=%s mcp=2 first=ade/C:\\bin\\ade.exe env=abc sys=Be brief. dirs=1 meta=t1]", cwd);
    CHECKF(strstr(r.log, expect), "log:\n%s\nwant %s", r.log, expect);
    // Stream adapter: thinking block, text block (m1), text block (m3).
    CHECK(acc->count == 3 && acc->blocks[0].kind == PART_THINKING && acc->blocks[1].kind == PART_TEXT && acc->stop == STOP_END);
    CHECK(acc->count == 3 && !strcmp(acc->blocks[1].text.data, "Hello, world"));
    accum_free(acc);
    free(acc);

    // Mode / config / model changes.
    CHECK(acp_set_mode(c, s->session_id, "code", err, sizeof(err)));
    AcpConfig* cfg = (AcpConfig*)calloc(1, sizeof(AcpConfig));
    CHECK(acp_set_config(c, s->session_id, "model", "m2", cfg, err, sizeof(err)) && cfg->count == 3 && !strcmp(cfg->options[1].current, "m2"));
    CHECK(acp_set_config_bool(c, s->session_id, "fast", true, cfg, err, sizeof(err)) && cfg->options[2].current_bool);
    CHECK(!strcmp(cfg->options[0].current, "code"));
    CHECK(acp_set_model(c, s->session_id, "m1", err, sizeof(err)));
    free(cfg);
    for (u32 i = 0; i < 100 && strcmp(r.mode, "code"); ++i) Sleep(10);
    CHECK(!strcmp(r.mode, "code"));
    acp_close(c);
    free(s);
    rec_free(&r);
}

TEST(test_acp_permission_fs, "acp: permission round trip, fs read / write inside the cwd, refused outside") {
    Rec r;
    rec_init(&r);
    char err[512], cwd[MAX_PATH * 3], other[MAX_PATH * 3], rd[MAX_PATH * 3], wr[MAX_PATH * 3], outside[MAX_PATH * 3];
    test_temp_path8("acp-fs", cwd, sizeof(cwd));
    test_temp_path8("acp-other", other, sizeof(other));
    make_dir(cwd);
    make_dir(other);
    snprintf(rd, sizeof(rd), "%s\\in.txt", cwd);
    snprintf(wr, sizeof(wr), "%s\\sub\\out.txt", cwd);
    snprintf(outside, sizeof(outside), "%s\\secret.txt", other);
    write_file(rd, "line one\r\nline two\r\nline three\r\n");
    write_file(outside, "secret\n");
    AcpClient* c = start(&r, nullptr, nullptr, err, sizeof(err));
    CHECKF(c != nullptr, "start: %s", err);
    if (!c) return;
    AcpSessionParams sp = {};
    sp.cwd = cwd;
    AcpSessionInfo* s = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    CHECK(acp_session_new(c, &sp, s, err, sizeof(err)));

    // Allowed: answered later from this thread, as the UI would.
    char prompt[2048];
    snprintf(prompt, sizeof(prompt), "files %s %s", rd, wr);
    AcpBlock b = text_block(prompt);
    struct Done { HANDLE ev; u8 stop; char err[600]; } done = { CreateEventW(nullptr, TRUE, FALSE, nullptr), 99, "" };
    CHECK(acp_prompt_async(c, s->session_id, &b, 1, [](void* u, u8 stop, const char* e) {
        Done* d = (Done*)u;
        d->stop = stop;
        strncpy_s(d->err, e, _TRUNCATE);
        SetEvent(d->ev);
    }, &done, err, sizeof(err)));
    CHECK(WaitForSingleObject(r.perm_ev, 5000) == WAIT_OBJECT_0);
    CHECK(!strcmp(r.perm_tool, "call-1") && !strcmp(r.perm_session, s->session_id) && r.perm_options == 3 && r.perm_kind0 == ACP_ALLOW_ONCE);
    acp_permission_respond(c, r.perm_token, "allow");
    acp_permission_respond(c, r.perm_token, "allow");      // a second answer is ignored
    CHECK(WaitForSingleObject(done.ev, 5000) == WAIT_OBJECT_0);
    CHECKF(done.stop == ACP_STOP_END_TURN, "stop %u %s", done.stop, done.err);
    CHECKF(strstr(r.log, "agent:m2:read=line two\n|write=ok"), "log:\n%s", r.log);
    CHECK(strstr(r.log, "tool_call:call-1\npermission:call-1\ntool_update:call-1:1\ntool_update:call-1:2\n") != nullptr);
    CHECK(!strcmp(r.tool_title, "Read and write") && r.tool_kind == ACP_KIND_EDIT && r.loc0_line == 2 && !strcmp(r.loc0, rd));
    CHECKF(strstr(r.raw_in, "\"read\":") != nullptr, "%s", r.raw_in);
    CHECK(r.final_status == ACP_TOOL_COMPLETED && r.diff_new_file && !strcmp(r.diff_path, wr));
    u32 len = 0;
    char* got = test_read_file(wr, &len);
    CHECK(got && !strcmp(got, "written by fake\nline 2\n"));
    free(got);
    CHECK(!_stricmp(r.written, wr));

    // An existing CRLF file keeps its line endings when rewritten.
    r.log[0] = 0;
    r.answer = "allow";
    snprintf(prompt, sizeof(prompt), "files %s %s", rd, rd);
    b = text_block(prompt);
    u8 stop = 99;
    CHECK(acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)) && stop == ACP_STOP_END_TURN);
    got = test_read_file(rd, &len);
    CHECKF(got && !strcmp(got, "written by fake\r\nline 2\r\n"), "%s", got ? got : "(null)");
    free(got);

    // Outside the session's folders: both refused, the file untouched.
    r.log[0] = 0;
    snprintf(prompt, sizeof(prompt), "files %s %s", outside, outside);
    b = text_block(prompt);
    CHECK(acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)) && stop == ACP_STOP_END_TURN);
    CHECKF(strstr(r.log, "read=error access denied") && strstr(r.log, "|write=error access denied"), "log:\n%s", r.log);
    got = test_read_file(outside, &len);
    CHECK(got && !strcmp(got, "secret\n"));
    free(got);

    // Plan mode: writes refused even inside the folders (the agent may have no plan mode of its own); reads work.
    r.log[0] = 0;
    r.read_only = true;
    snprintf(prompt, sizeof(prompt), "files %s %s", rd, wr);
    b = text_block(prompt);
    CHECK(acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)) && stop == ACP_STOP_END_TURN);
    CHECKF(strstr(r.log, "read=line 2") && strstr(r.log, "|write=error access denied: the session is in plan mode"), "log:\n%s", r.log);
    r.read_only = false;

    // Rejected by the user.
    r.log[0] = 0;
    r.answer = "reject";
    snprintf(prompt, sizeof(prompt), "files %s %s", rd, wr);
    b = text_block(prompt);
    CHECK(acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)) && stop == ACP_STOP_END_TURN);
    CHECK(strstr(r.log, "agent:m2:denied") != nullptr);
    acp_close(c);
    CloseHandle(done.ev);
    free(s);
    rec_free(&r);

    // A client root (AcpOpts.roots) widens what fs/* may touch.
    rec_init(&r);
    r.answer = "allow";
    c = start(&r, nullptr, other, err, sizeof(err));
    s = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    CHECK(c && acp_session_new(c, &sp, s, err, sizeof(err)));
    snprintf(prompt, sizeof(prompt), "files %s %s\\new.txt", outside, other);
    b = text_block(prompt);
    CHECK(c && acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)));
    CHECKF(strstr(r.log, "read=error Resource not found") == nullptr && strstr(r.log, "|write=ok"), "log:\n%s", r.log);
    acp_close(c);
    free(s);
    rec_free(&r);

    // Read-only client roots (AcpOpts.ro_roots, for skill folders): fs/read_text_file succeeds, fs/write_text_file is denied.
    rec_init(&r);
    r.answer = "allow";
    c = start(&r, nullptr, nullptr, err, sizeof(err), other);
    s = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    CHECK(c && acp_session_new(c, &sp, s, err, sizeof(err)));
    snprintf(prompt, sizeof(prompt), "files %s %s\\ro.txt", outside, other);
    b = text_block(prompt);
    CHECK(c && acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)));
    CHECKF(!strstr(r.log, "read=error") && strstr(r.log, "|write=error access denied"), "log:\n%s", r.log);
    acp_close(c);
    free(s);
    rec_free(&r);
}

TEST(test_acp_cancel, "acp: session/cancel (running turn, pending permission)") {
    Rec r;
    rec_init(&r);
    char err[512], cwd[MAX_PATH * 3];
    test_temp_path8("acp-cancel", cwd, sizeof(cwd));
    make_dir(cwd);
    AcpClient* c = start(&r, nullptr, nullptr, err, sizeof(err));
    if (!c) {
        CHECKF(c != nullptr, "start: %s", err);
        return;
    }
    AcpSessionParams sp = {};
    sp.cwd = cwd;
    AcpSessionInfo* s = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    CHECK(acp_session_new(c, &sp, s, err, sizeof(err)));
    struct Done { HANDLE ev; u8 stop; } done = { CreateEventW(nullptr, FALSE, FALSE, nullptr), 99 };
    auto fn = [](void* u, u8 stop, const char*) {
        Done* d = (Done*)u;
        d->stop = stop;
        SetEvent(d->ev);
    };
    AcpBlock b = text_block("wait");
    CHECK(acp_prompt_async(c, s->session_id, &b, 1, fn, &done, err, sizeof(err)));
    for (u32 i = 0; i < 200 && !strstr(r.log, "waiting"); ++i) Sleep(10);
    const u64 t0 = GetTickCount64();
    acp_cancel(c, s->session_id);
    CHECK(WaitForSingleObject(done.ev, 5000) == WAIT_OBJECT_0 && done.stop == ACP_STOP_CANCELLED);
    CHECK(GetTickCount64() - t0 < 3000);
    // Cancel while a permission prompt is open: the client answers it "cancelled" itself.
    b = text_block("permwait");
    CHECK(acp_prompt_async(c, s->session_id, &b, 1, fn, &done, err, sizeof(err)));
    CHECK(WaitForSingleObject(r.perm_ev, 5000) == WAIT_OBJECT_0);
    acp_cancel(c, s->session_id);
    CHECK(WaitForSingleObject(done.ev, 5000) == WAIT_OBJECT_0 && done.stop == ACP_STOP_CANCELLED);
    CHECK(r.perm_cancelled == 1);
    acp_permission_respond(c, r.perm_token, "a");      // too late: ignored
    CHECK(acp_alive(c));
    CloseHandle(done.ev);
    acp_close(c);
    free(s);
    rec_free(&r);
}

TEST(test_acp_updates_load_crash, "acp: plan / usage / config updates, session/load replay, crash, version mismatch") {
    Rec r;
    rec_init(&r);
    char err[512], cwd[MAX_PATH * 3];
    test_temp_path8("acp-extra", cwd, sizeof(cwd));
    make_dir(cwd);
    AcpClient* c = start(&r, nullptr, nullptr, err, sizeof(err));
    if (!c) {
        CHECKF(c != nullptr, "start: %s", err);
        return;
    }
    AcpSessionParams sp = {};
    sp.cwd = cwd;
    AcpSessionInfo* s = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    CHECK(acp_session_new(c, &sp, s, err, sizeof(err)));
    AcpBlock b = text_block("extras");
    u8 stop = 99;
    CHECK(acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)) && stop == ACP_STOP_MAX_TURN_REQUESTS);
    CHECK(acp_stop_reason(stop) == STOP_PAUSE);
    CHECK(r.plan_count == 2 && !strcmp(r.plan0, "Step one"));
    CHECK(r.used == 53000 && r.size == 200000 && r.cost > 0.04 && r.cost < 0.05 && !strcmp(r.currency, "USD"));
    CHECK(!strcmp(r.title, "Fake title") && !strcmp(r.mode, "code") && r.cfg_count == 3 && !strcmp(r.cfg_model, "m1"));
    CHECKF(strstr(r.log, "plan:2\nusage\ninfo:Fake title\nmode:code\nconfig:3\n") != nullptr, "log:\n%s", r.log);   // unknown kind skipped

    // session/load replays history before answering.
    r.log[0] = 0;
    AcpSessionInfo* s2 = (AcpSessionInfo*)calloc(1, sizeof(AcpSessionInfo));
    CHECKF(acp_session_load(c, "sess-old", &sp, s2, err, sizeof(err)), "load: %s", err);
    CHECK(!strcmp(s2->session_id, "sess-old") && s2->has_modes);
    CHECKF(!strncmp(r.log, "user:earlier question\nagent:a0:earlier answer\n", 46), "log:\n%s", r.log);

    // Crash mid-turn: the prompt ends with an error, on_closed fires, stderr is kept.
    b = text_block("crash");
    CHECK(!acp_prompt(c, s->session_id, &b, 1, &stop, err, sizeof(err)) && stop == ACP_STOP_ERROR);
    CHECKF(strstr(err, "exited (code 5)"), "err: %s", err);
    CHECK(WaitForSingleObject(r.closed_ev, 5000) == WAIT_OBJECT_0 && strstr(r.closed_why, "fake-acp: crashing"));
    CHECK(!acp_alive(c));
    CHECK(!acp_set_mode(c, s->session_id, "ask", err, sizeof(err)));
    acp_close(c);
    free(s);
    free(s2);
    rec_free(&r);

    // An agent speaking another protocol version is refused.
    rec_init(&r);
    CHECK(start(&r, "--version 2", nullptr, err, sizeof(err)) == nullptr && strstr(err, "ACP version 2"));
    rec_free(&r);
    AcpOpts o = {};
    CHECK(acp_start(&o, err, sizeof(err)) == nullptr);
}

TEST(test_acp_stream_adapter, "acp: update → stream events (blocks per kind / message id, stop mapping)") {
    StreamAccum* a = (StreamAccum*)calloc(1, sizeof(StreamAccum));
    accum_init(a);
    StreamSink sink = { a, [](void* x, const StreamEvent* e) { accum_on_event((StreamAccum*)x, e); } };
    AcpStreamState st;
    acp_stream_init(&st);
    AcpUpdate u = {};
    u.content.type = ACP_TEXT;
    auto feed = [&](u8 kind, const char* mid, const char* text) {
        u.kind = kind;
        u.message_id = mid;
        u.content.text = text;
        u.content.text_len = (u32)strlen(text);
        acp_update_to_stream(&st, &u, &sink);
    };
    feed(ACP_UPD_THOUGHT_CHUNK, "", "think ");
    feed(ACP_UPD_THOUGHT_CHUNK, "", "more");
    feed(ACP_UPD_AGENT_CHUNK, "a", "one ");
    feed(ACP_UPD_AGENT_CHUNK, "a", "two");
    feed(ACP_UPD_AGENT_CHUNK, "b", "three");
    feed(ACP_UPD_USER_CHUNK, "", "ignored");
    feed(ACP_UPD_AGENT_CHUNK, "", "");
    acp_stream_finish(&st, ACP_STOP_REFUSAL, nullptr, &sink);
    CHECK(a->count == 3 && a->stop == STOP_REFUSAL && a->started);
    if (a->count == 3) {
        CHECK(a->blocks[0].kind == PART_THINKING && !strcmp(a->blocks[0].text.data, "think more"));
        CHECK(!strcmp(a->blocks[1].text.data, "one two") && !strcmp(a->blocks[2].text.data, "three"));
        CHECK(!a->blocks[2].open);
    }
    accum_free(a);
    accum_init(a);
    acp_stream_init(&st);
    acp_stream_finish(&st, ACP_STOP_ERROR, "agent died", &sink);
    CHECK(a->error && strstr(a->error_msg, "agent died"));
    accum_free(a);
    free(a);
}
