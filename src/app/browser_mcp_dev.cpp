// Dev check for scripted GUI runs, no effect otherwise:
//   ADE_BROWSER_MCP_SCRIPT=<file>   once the ade MCP server is registered, runs the file's lines on a worker thread:
//                                     <tool> <json args>     call mcp__ade__<tool> through the hub
//                                     sleep <ms>
//                                     pipe <method> <json params>   one stateless request over the named pipe
//                                     caller active | chat | none    later calls come from the active chat, the
//                                                                    @chat one (its sess_token) or no known session
//                                     # comment
//                                   In args, @{text} becomes the ref of the first line of the latest browser_snapshot
//                                   result containing `text` (e.g. "ref":"@{button "Save"}"); @chat the chat reference
//                                   the latest chat_new printed ("Started chat <ref>").
//   ADE_BROWSER_MCP_OUT=<file>      results (default <script>.out.txt); images go to <out>.<n>.png / .jpg
#include "app/browser_mcp_internal.h"
#include "app/ade_mcp.h"
#include "app/state.h"
#include "zc/fileio.h"
#include "zc/json.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "mcp/hub.h"
#include "mcp/local_gateway.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

namespace {
struct DevRun {
    char script[1024], out[1024];
    char* text;
    u32 len;
    Vec<char> log;
};
}  // namespace

static DevRun s_dev;

static void flush_log() { file_write_atomic(s_dev.out, s_dev.log.data, s_dev.log.count); }

static int b64v(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static void save_image(const McpImage* im, u32 n) {
    Vec<char> bin = {};
    u32 acc = 0, bits = 0;
    for (u32 i = 0; i < im->b64.count; ++i) {
        const int v = b64v(im->b64.data[i]);
        if (v < 0) continue;
        acc = (acc << 6) | (u32)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            const char b = (char)((acc >> bits) & 0xFF);
            buf_append(&bin, &b, 1);
        }
    }
    char p[1100];
    snprintf(p, sizeof(p), "%s.%u.%s", s_dev.out, n, strstr(im->mime, "jpeg") ? "jpg" : "png");
    file_write_atomic(p, bin.data, bin.count);
    buf_printf(&s_dev.log, "[image %s, %u bytes -> %s]\n", im->mime, bin.count, p);
    vec_free(&bin);
}

static void pipe_request(const char* method, const char* params) {
    wchar_t name[200];
    wide_from_utf8_trunc(name, 200, ade_mcp_pipe_name());
    HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        buf_printf(&s_dev.log, "pipe: open failed (%lu)\n", GetLastError());
        return;
    }
    Vec<char> req = {};
    buf_printf(&req, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\",\"params\":", method);
    // Stateless (2026-07-28) request: the version goes in params._meta.
    const char* p = *params ? params : "{}";
    const char* brace = strchr(p, '{');
    if (brace) {
        buf_append(&req, p, (u32)(brace - p) + 1);
        buf_printf(&req, "\"_meta\":{\"io.modelcontextprotocol/protocolVersion\":\"2026-07-28\"}%s", brace[1] == '}' ? "" : ",");
        buf_append(&req, brace + 1, (u32)strlen(brace + 1));
    }
    buf_append(&req, "}\n", 2);
    DWORD n = 0;
    WriteFile(h, req.data, req.count, &n, nullptr);
    Vec<char> reply = {};
    char buf[4096];
    while (!memchr(reply.data ? reply.data : "", '\n', reply.count) && ReadFile(h, buf, sizeof(buf), &n, nullptr) && n) buf_append(&reply, buf, n);
    CloseHandle(h);
    const u32 show = reply.count > 1500 ? 1500 : reply.count;
    buf_printf(&s_dev.log, "pipe %s -> %u bytes: ", method, reply.count);
    buf_append(&s_dev.log, reply.data, show);
    buf_append(&s_dev.log, show < reply.count ? "...\n" : "\n", show < reply.count ? 4 : 1);
    vec_free(&req);
    vec_free(&reply);
}

static char s_chat[96];        // @chat
static char s_caller[40];       // caller directive: token used for later calls

static void caller_active(void* u) {
    const AgentSession* s = state_active_session();
    str_copy((char*)u, sizeof(s_caller), s ? sess_token(s) : "");
}

static void caller_chat(void* u) {
    const char* slash = strchr(s_chat, '/');
    if (!slash) return;
    for (u32 i = 0; i < g_sessions.count; ++i)
        if (!strncmp(g_sessions.open[i].project, s_chat, (size_t)(slash - s_chat)) && !g_sessions.open[i].project[slash - s_chat] &&
            !strcmp(g_sessions.open[i].id, slash + 1))
            str_copy((char*)u, sizeof(s_caller), sess_token(g_sessions.open[i].s));
}

// Expands @{text} → eN from `snap` and @chat into `out` (NUL-terminated).
static void expand_refs(const char* args, const Vec<char>* snap, Vec<char>* out) {
    out->count = 0;
    for (const char* p = args; *p;) {
        if (!strncmp(p, "@chat", 5)) {
            buf_append(out, s_chat, (u32)strlen(s_chat));
            p += 5;
            continue;
        }
        if (*p != '@' || p[1] != '{') {
            const char* next = p + 1;
            while (*next && *next != '@') ++next;
            buf_append(out, p, (u32)(next - p));
            p = next;
            continue;
        }
        const char* at = strstr(p, "@{");
        const char* end = at ? strchr(at, '}') : nullptr;
        if (!at || !end) {
            buf_append(out, p, (u32)strlen(p));
            break;
        }
        buf_append(out, p, (u32)(at - p));
        char want[256] = {};
        const u32 wn = (u32)(end - at - 2) < sizeof(want) - 1 ? (u32)(end - at - 2) : (u32)sizeof(want) - 1;
        memcpy(want, at + 2, wn);
        const char* hit = snap->data ? strstr(snap->data, want) : nullptr;
        const char* ref = hit ? strstr(hit, "[ref=") : nullptr;
        const char* nl = hit ? strchr(hit, '\n') : nullptr;
        if (ref && (!nl || ref < nl)) {
            ref += 5;
            const char* q = strchr(ref, ']');
            buf_append(out, ref, q ? (u32)(q - ref) : 0);
        } else {
            buf_append(out, "e0", 2);
        }
        p = end + 1;
    }
    buf_append(out, "", 1);
}

static DWORD WINAPI dev_thread(void*) {
    Vec<char> snap = {}, expanded = {};
    buf_printf(&s_dev.log, "pipe: %s\n", ade_mcp_pipe_name());
    McpToolSnapshot* tools = mcp_hub_tools();
    u32 n = 0;
    for (u32 i = 0; tools && i < tools->count; ++i)
        if (!strcmp(tools->tools[i].server, "ade")) ++n;
    buf_printf(&s_dev.log, "hub: %u ade tools, first %s\n\n", n, tools && tools->count ? tools->tools[0].name : "-");
    mcp_hub_tools_release(tools);
    flush_log();
    u32 images = 0;
    for (u32 i = 0; i < s_dev.len;) {
        u32 e = i;
        while (e < s_dev.len && s_dev.text[e] != '\n') ++e;
        s_dev.text[e] = 0;
        char* line = s_dev.text + i;
        i = e + 1;
        while (*line == ' ' || *line == '\t') ++line;
        size_t ll = strlen(line);
        while (ll && (line[ll - 1] == '\r' || line[ll - 1] == ' ')) line[--ll] = 0;
        if (!*line || *line == '#') continue;
        char* args = strchr(line, ' ');
        if (args) *args++ = 0;
        else args = (char*)"";
        if (!strcmp(line, "sleep")) {
            Sleep((DWORD)atoi(args));
            continue;
        }
        if (!strcmp(line, "dump")) {        // dump <file>: the current tab's event ring (test fixtures)
            Vec<char> ev = {};
            u64 last = 0;
            cdp_events_read(bm_current(s_caller), 0, nullptr, &ev, &last);
            file_write_atomic(args, ev.data, ev.count);
            buf_printf(&s_dev.log, "dump -> %s (%u bytes)\n", args, ev.count);
            vec_free(&ev);
            continue;
        }
        if (!strcmp(line, "cdp")) {         // cdp <Method> <params>: raw result into the log
            char* params = strchr(args, ' ');
            if (params) *params++ = 0;
            expand_refs(params ? params : "{}", &snap, &expanded);
            Vec<char> r = {};
            const bool ok = cdp_call_sync(bm_current(s_caller), args, expanded.data, &r, 10000);
            buf_printf(&s_dev.log, "cdp %s %s -> ok=%d\n", args, expanded.data, ok);
            buf_append(&s_dev.log, r.data, r.count > 3000 ? 3000 : r.count);
            buf_append(&s_dev.log, "\n", 1);
            vec_free(&r);
            continue;
        }
        if (!strcmp(line, "caller")) {
            s_caller[0] = 0;
            if (!strcmp(args, "active")) browser_run_on_ui(caller_active, s_caller, 5000);
            if (!strcmp(args, "chat")) browser_run_on_ui(caller_chat, s_caller, 5000);
            buf_printf(&s_dev.log, "caller: %s\n", s_caller[0] ? s_caller : "(none)");
            continue;
        }
        if (!strcmp(line, "pipe")) {
            char* params = strchr(args, ' ');
            if (params) *params++ = 0;
            pipe_request(args, params ? params : "");
            flush_log();
            continue;
        }
        char name[96];
        snprintf(name, sizeof(name), "mcp__ade__%s", line);
        expand_refs(*args ? args : "{}", &snap, &expanded);
        Vec<char> wrapped = {};
        const char* call_name = name;
        const char* call_args = expanded.data;
        u32 call_len = expanded.count - 1;
        if (const LocalGateway* gw = ade_mcp_gateway(); gw && local_gateway_find(gw, line)) {
            JsonWriter w;
            jw_init(&w, &wrapped);
            jw_obj_begin(&w);
            jw_key(&w, "tool");
            jw_str(&w, line);
            jw_key(&w, "args");
            jw_raw(&w, expanded.data, expanded.count - 1);
            jw_obj_end(&w);
            buf_append(&wrapped, "", 1);
            call_name = "mcp__ade__act";
            call_args = wrapped.data;
            call_len = wrapped.count - 1;
        }
        McpToolResult r = {};
        const f64 t0 = timer_now();
        const McpCallCtx ctx = { s_caller, nullptr };
        mcp_call_ctx_set(&ctx);
        const bool ok = mcp_hub_call(call_name, call_args, call_len, &r, nullptr, 90000);
        mcp_call_ctx_set(nullptr);
        vec_free(&wrapped);
        if (const char* started = r.text.data ? strstr(r.text.data, "Started chat ") : nullptr) {
            u32 k = 0;
            for (started += 13; *started && *started != ' ' && *started != '\n' && k < sizeof(s_chat) - 1; ++started) s_chat[k++] = *started;
            s_chat[k] = 0;
        }
        buf_printf(&s_dev.log, "== %s %s\n-- ok=%d error=%d %.2f s\n", line, expanded.data, ok, r.is_error, timer_now() - t0);
        if (r.text.count) buf_append(&s_dev.log, r.text.data, r.text.count);
        if (!strcmp(line, "browser_snapshot") && r.text.count) {
            snap.count = 0;
            buf_append(&snap, r.text.data, r.text.count);
            buf_append(&snap, "", 1);
        }
        buf_append(&s_dev.log, "\n", 1);
        for (u32 k = 0; k < r.image_count; ++k) save_image(&r.images[k], ++images);
        buf_append(&s_dev.log, "\n", 1);
        mcp_result_free(&r);
        flush_log();
    }
    buf_printf(&s_dev.log, "== done\n");
    flush_log();
    vec_free(&snap);
    vec_free(&expanded);
    return 0;
}

void bm_dev_start() {
    const DWORD n = GetEnvironmentVariableA("ADE_BROWSER_MCP_SCRIPT", s_dev.script, sizeof(s_dev.script));
    if (!n || n >= sizeof(s_dev.script)) return;
    const DWORD m = GetEnvironmentVariableA("ADE_BROWSER_MCP_OUT", s_dev.out, sizeof(s_dev.out));
    if (!m || m >= sizeof(s_dev.out)) snprintf(s_dev.out, sizeof(s_dev.out), "%s.out.txt", s_dev.script);
    s_dev.text = file_read_all(s_dev.script, 1 << 20, &s_dev.len);
    if (!s_dev.text) return;
    HANDLE t = CreateThread(nullptr, 0, dev_thread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}
