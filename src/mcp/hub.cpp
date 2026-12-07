// Hub server lifecycle: configuration, worker threads (start, list, refetch), status (see hub.h).
#include "mcp/hub_internal.h"
#include "zc/proc.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>

Hub g_hub;

namespace {
struct WorkerArg {
    u32 index, gen;
};
}  // namespace

// Event callbacks get (index, gen) packed into the user pointer: a stale instance's callbacks are ignored.
static void* pack(u32 index, u32 gen) { return (void*)(uintptr_t)(((u64)gen << 8) | index); }
static HubServer* unpack_locked(void* user) {
    const u64 v = (u64)(uintptr_t)user;
    const u32 index = (u32)(v & 0xFF), gen = (u32)(v >> 8);
    HubServer* s = index < MCP_HUB_MAX_SERVERS ? &g_hub.servers[index] : nullptr;
    return s && s->used && s->gen == gen ? s : nullptr;
}

static HubServer* find_locked(const char* name) {
    for (u32 i = 0; i < MCP_HUB_MAX_SERVERS; ++i)
        if (g_hub.servers[i].used && !strcmp(g_hub.servers[i].name, name)) return &g_hub.servers[i];
    return nullptr;
}

static void on_tools_changed(void* user) {
    AcquireSRWLockShared(&g_hub.lock);
    HubServer* s = unpack_locked(user);
    if (s && s->wake) {
        InterlockedExchange(&s->refetch, 1);
        SetEvent(s->wake);
    }
    ReleaseSRWLockShared(&g_hub.lock);
}

static void last_line(const Vec<char>* log, char* out, u32 cap) {
    out[0] = 0;
    u32 n = log->count;
    while (n && (log->data[n - 1] == '\n' || log->data[n - 1] == '\r' || log->data[n - 1] == ' ')) --n;
    u32 s = n;
    while (s && log->data[s - 1] != '\n') --s;
    if (n > s) snprintf(out, cap, "%.*s", (int)(n - s < 300 ? n - s : 300), log->data + s);
}

static void on_closed(void* user, const char* why) {
    AcquireSRWLockExclusive(&g_hub.lock);
    HubServer* s = unpack_locked(user);
    const bool changed = s && s->status == MCP_READY;
    if (changed) {
        s->status = MCP_FAILED;
        char tail[320] = "";
        if (s->client) {
            Vec<char> log = {};
            mcp_client_stderr(s->client, &log);
            last_line(&log, tail, sizeof(tail));
            vec_free(&log);
        }
        snprintf(s->message, sizeof(s->message), "%s%s%s", why, tail[0] ? "; stderr: " : "", tail);
        hub_rebuild_locked();
    }
    ReleaseSRWLockExclusive(&g_hub.lock);
    if (changed) hub_notify();
}

// Command line from the config: program + one argument per line; .cmd / .bat (npx, uvx shims) run through cmd.exe.
static bool build_cmdline(const McpServerConf* c, Vec<char>* cmd, char* err, u32 cap) {
    char exe[1024] = "";
    const char* prog = c->command;
    const char* ext = strrchr(prog, '.');
    const bool has_ext = ext && !strchr(ext, '\\') && !strchr(ext, '/');
    if (!has_ext) {
        const bool has_dir = strchr(prog, '\\') || strchr(prog, '/');
        char tryname[1100];
        static const char* const k_exts[] = { ".exe", ".cmd", ".bat" };
        for (const char* e : k_exts) {
            snprintf(tryname, sizeof(tryname), "%s%s", prog, e);
            bool found;
            if (has_dir) {
                found = path_is_file(tryname);
                if (found) strncpy_s(exe, tryname, _TRUNCATE);
            } else {
                found = proc_find_exe(tryname, nullptr, exe, sizeof(exe));
            }
            if (found) break;
            exe[0] = 0;
        }
    }
    if (!exe[0]) strncpy_s(exe, prog, _TRUNCATE);
    const char* x = strrchr(exe, '.');
    const bool script = x && (!_stricmp(x, ".cmd") || !_stricmp(x, ".bat"));
    Vec<char> inner = {};
    if (script && !cmdline_arg_cmd(&inner, exe)) {
        snprintf(err, cap, "the program path can't be passed through cmd.exe (it holds \" %% ! or a line break)");
        return false;
    }
    if (!script) cmdline_arg(&inner, exe);
    for (const char* a = c->args; *a;) {
        const char* nl = strchr(a, '\n');
        const u32 n = nl ? (u32)(nl - a) : (u32)strlen(a);
        char arg[2048];
        u32 m = n < sizeof(arg) - 1 ? n : (u32)sizeof(arg) - 1;
        memcpy(arg, a, m);
        while (m && arg[m - 1] == '\r') --m;
        arg[m] = 0;
        // A .cmd / .bat line is parsed by cmd.exe first: its operators must stay text.
        if (m && script && !cmdline_arg_cmd(&inner, arg)) {
            snprintf(err, cap, "argument \"%.100s\" can't be passed through cmd.exe to a .cmd / .bat server (\" %% ! or a line break)", arg);
            vec_free(&inner);
            return false;
        }
        if (m && !script) cmdline_arg(&inner, arg);
        a = nl ? nl + 1 : a + n;
    }
    if (!inner.data) {
        snprintf(err, cap, "out of memory");
        return false;
    }
    if (script) {   // cmd /s /c "<line>": the outer quotes are stripped, the rest runs as typed
        buf_append(cmd, "cmd.exe /d /s /c \"", 18);
        buf_append(cmd, inner.data, inner.count);
        buf_append(cmd, "\"", 1);
    } else {
        buf_append(cmd, inner.data, inner.count);
    }
    vec_free(&inner);
    return cmd->data != nullptr;
}

static DWORD WINAPI worker(void* p) {
    const WorkerArg a = *(WorkerArg*)p;
    free(p);
    HubServer* s = &g_hub.servers[a.index];
    // The conf is only rewritten while no worker runs (configure stops first): reading it here is safe.
    const McpServerConf* conf = &s->conf;
    char err[1024] = "";
    Vec<char> cmd = {};
    Vec<char> envbuf = {};
    const char* envs[64];
    u32 env_count = 0;
    McpClientOpts o = {};
    if (conf->url[0]) {
        o.url = conf->url;
    } else if (build_cmdline(conf, &cmd, err, sizeof(err))) {
        o.cmdline = cmd.data;
        o.cwd = s->cwd[0] ? s->cwd : nullptr;
        buf_append(&envbuf, conf->env, (u32)strlen(conf->env));
        for (char* e = envbuf.data; e && *e && env_count < ARRAY_COUNT(envs);) {
            char* nl = strchr(e, '\n');
            if (nl) *nl = 0;
            u32 l = (u32)strlen(e);
            while (l && e[l - 1] == '\r') e[--l] = 0;
            if (strchr(e, '=')) envs[env_count++] = e;
            e = nl ? nl + 1 : e + l;
        }
        o.env = envs;
        o.env_count = env_count;
    }
    o.roots = g_hub.roots;
    o.root_count = g_hub.root_count;
    o.cancel = &s->stop;
    o.events = McpClientEvents{ pack(a.index, a.gen), on_tools_changed, on_closed };
    McpClient* c = (o.url || o.cmdline) ? mcp_client_start(&o, err, sizeof(err)) : nullptr;
    vec_free(&cmd);
    vec_free(&envbuf);
    McpToolList list = {};
    bool listed = c && mcp_client_list_tools(c, &list, err, sizeof(err));
    bool handed = false;
    for (;;) {
        AcquireSRWLockExclusive(&g_hub.lock);
        const bool stale = s->stop || s->gen != a.gen;
        if (!stale) {
            if (listed) {
                mcp_tool_list_free(&s->tools);
                s->tools = list;
                list = {};
                if (!s->client) {
                    McpClientInfo info;
                    mcp_client_info(c, &info);
                    mcp_client_addref(c);   // the hub's reference (closed by stop_server); the worker keeps its own
                    s->client = c;
                    handed = true;
                    strncpy_s(s->protocol, info.version, _TRUNCATE);
                    snprintf(s->message, sizeof(s->message), "%s%s%s, MCP %s", info.server_name[0] ? info.server_name : s->name,
                             info.server_version[0] ? " " : "", info.server_version, info.version);
                }
                s->status = MCP_READY;
            } else if (!s->client) {
                s->status = MCP_FAILED;
                strncpy_s(s->message, err[0] ? err : "failed to start", _TRUNCATE);
            }
            hub_rebuild_locked();
        }
        ReleaseSRWLockExclusive(&g_hub.lock);
        mcp_tool_list_free(&list);
        if (!stale) hub_notify();
        if (stale || !listed) break;
        // Ready: wait for a list change or stop.
        WaitForSingleObject(s->wake, INFINITE);
        if (s->stop) break;
        if (!InterlockedExchange(&s->refetch, 0)) continue;
        listed = mcp_client_list_tools(c, &list, err, sizeof(err));
        if (!listed) {      // keep the previous list; the transport callbacks report a dead server
            mcp_tool_list_free(&list);
            listed = true;
            continue;
        }
    }
    if (c && handed) mcp_client_release(c);     // the hub's reference is closed by stop_server
    else if (c) mcp_client_close(c);            // never handed to the hub
    return 0;
}

// ---- control ----

static void refuse_reserved_locked(HubServer* s) {
    s->status = MCP_FAILED;
    s->protocol[0] = 0;
    snprintf(s->message, sizeof(s->message), "the name \"%s\" is taken by one of the app's own MCP servers: rename this server", s->name);
}

static bool start_locked(HubServer* s, char* err, u32 cap) {
    if (s->local || s->thread) return s->local;
    if (hub_name_reserved_locked(s->name)) {
        refuse_reserved_locked(s);
        snprintf(err, cap, "%s", s->message);
        return false;
    }
    s->stop = false;
    s->refetch = 0;
    ++s->gen;
    s->status = MCP_STARTING;
    s->message[0] = 0;
    s->protocol[0] = 0;
    if (!s->wake) s->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    WorkerArg* a = (WorkerArg*)malloc(sizeof(WorkerArg));
    if (a) {
        a->index = (u32)(s - g_hub.servers);
        a->gen = s->gen;
    }
    s->thread = a && s->wake ? CreateThread(nullptr, 0, worker, a, 0, nullptr) : nullptr;
    if (!s->thread) {
        free(a);
        s->status = MCP_FAILED;
        snprintf(s->message, sizeof(s->message), "can't start a worker thread");
        snprintf(err, cap, "%s", s->message);
        return false;
    }
    return true;
}

// Stops the worker and the client. Takes and releases the lock itself (the worker needs it to finish).
static void stop_server(HubServer* s, bool remove) {
    AcquireSRWLockExclusive(&g_hub.lock);
    HANDLE t = s->thread;
    McpClient* c = s->client;
    s->thread = nullptr;
    s->client = nullptr;
    s->stop = true;
    ++s->gen;
    if (s->wake) SetEvent(s->wake);
    if (!s->local) {
        s->status = MCP_STOPPED;
        s->message[0] = 0;
        s->protocol[0] = 0;
    }
    hub_rebuild_locked();
    ReleaseSRWLockExclusive(&g_hub.lock);
    if (c) mcp_client_close(c);     // fails in-flight calls; the worker's own reference was the hub's
    if (t) {
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
    }
    AcquireSRWLockExclusive(&g_hub.lock);
    mcp_tool_list_free(&s->tools);
    if (remove) {
        if (s->wake) CloseHandle(s->wake);
        *s = {};
        hub_rebuild_locked();
    }
    ReleaseSRWLockExclusive(&g_hub.lock);
}

void mcp_hub_init(const char* const* roots, u32 root_count) {
    if (g_hub.ready) mcp_hub_shutdown();
    g_hub = {};
    InitializeSRWLock(&g_hub.lock);
    if (root_count && roots) {
        g_hub.roots = (char**)calloc(root_count, sizeof(char*));
        for (u32 i = 0; g_hub.roots && i < root_count; ++i)
            if (roots[i]) g_hub.roots[g_hub.root_count++] = _strdup(roots[i]);
    }
    AcquireSRWLockExclusive(&g_hub.lock);
    g_hub.ready = true;
    hub_rebuild_locked();
    ReleaseSRWLockExclusive(&g_hub.lock);
}

void mcp_hub_shutdown() {
    if (!g_hub.ready) return;
    // Every server at once (stop_server's steps, side by side): clients close in parallel, then the workers end.
    McpClient* clients[MCP_HUB_MAX_SERVERS];
    HANDLE threads[MCP_HUB_MAX_SERVERS];
    u32 nc = 0, nt = 0;
    AcquireSRWLockExclusive(&g_hub.lock);
    for (HubServer& s : g_hub.servers) {
        if (!s.used) continue;
        if (s.client) clients[nc++] = s.client;
        if (s.thread) threads[nt++] = s.thread;
        s.client = nullptr;
        s.thread = nullptr;
        s.stop = true;
        ++s.gen;
        if (s.wake) SetEvent(s.wake);
    }
    hub_rebuild_locked();
    ReleaseSRWLockExclusive(&g_hub.lock);
    mcp_clients_close(clients, nc);
    for (u32 i = 0; i < nt; ++i) {
        WaitForSingleObject(threads[i], INFINITE);
        CloseHandle(threads[i]);
    }
    for (HubServer& s : g_hub.servers)
        if (s.used) stop_server(&s, true);
    AcquireSRWLockExclusive(&g_hub.lock);
    hub_snap_release(g_hub.snap);
    g_hub.snap = nullptr;
    g_hub.ready = false;
    g_hub.listener = nullptr;
    ReleaseSRWLockExclusive(&g_hub.lock);
    for (u32 i = 0; i < g_hub.root_count; ++i) free(g_hub.roots[i]);
    free(g_hub.roots);
    g_hub.roots = nullptr;
    g_hub.root_count = 0;
}

void mcp_hub_configure(const McpServerConf* confs, u32 count, const char* cwd, bool autostart) {
    if (!g_hub.ready) return;
    // Removed or changed servers stop first (outside the lock); changed running ones start again below.
    char restart[MCP_HUB_MAX_SERVERS][64] = {};
    u32 restart_count = 0;
    for (u32 i = 0; i < MCP_HUB_MAX_SERVERS; ++i) {
        HubServer* s = &g_hub.servers[i];
        if (!s->used || s->local) continue;
        const McpServerConf* match = nullptr;
        for (u32 k = 0; k < count && !match; ++k)
            if (!strcmp(confs[k].name, s->name)) match = &confs[k];
        const bool changed = match && (memcmp(match, &s->conf, sizeof(McpServerConf)) || strcmp(s->cwd, cwd ? cwd : ""));
        if (!match) {
            stop_server(s, true);
        } else if (changed || !match->enabled) {
            if (s->thread && match->enabled) strncpy_s(restart[restart_count++], s->name, _TRUNCATE);
            if (s->thread || s->status != MCP_STOPPED) stop_server(s, false);
        }
    }
    char err[256];
    AcquireSRWLockExclusive(&g_hub.lock);
    for (u32 k = 0; k < count; ++k) {
        if (!confs[k].name[0]) continue;
        HubServer* s = find_locked(confs[k].name);
        if (s && s->local) continue;
        if (!s) {
            for (u32 i = 0; i < MCP_HUB_MAX_SERVERS && !s; ++i)
                if (!g_hub.servers[i].used) s = &g_hub.servers[i];
            if (!s) break;
            *s = {};
            s->used = true;
            strncpy_s(s->name, confs[k].name, _TRUNCATE);
        }
        if (!s->thread) {   // stopped (or new): take the new settings
            s->conf = confs[k];
            strncpy_s(s->cwd, cwd ? cwd : "", _TRUNCATE);
        }
        if (hub_name_reserved_locked(s->name)) {
            if (!s->thread) refuse_reserved_locked(s);
            continue;
        }
        bool again = false;
        for (u32 r = 0; r < restart_count && !again; ++r) again = !strcmp(restart[r], s->name);
        if ((autostart || again) && confs[k].enabled && !s->thread) start_locked(s, err, sizeof(err));
    }
    hub_rebuild_locked();
    ReleaseSRWLockExclusive(&g_hub.lock);
    hub_notify();
}

bool mcp_hub_add_local(const char* name, const McpServerCore* core) {
    if (!g_hub.ready || !name || !*name || !core) return false;
    AcquireSRWLockExclusive(&g_hub.lock);
    HubServer* s = find_locked(name);
    bool ok = false;
    if (s && !s->local && !s->thread) {     // a configured server refused for this name (never started): ours wins
        mcp_tool_list_free(&s->tools);
        if (s->wake) CloseHandle(s->wake);
        *s = {};
        s = nullptr;
    }
    if (!s) {
        for (u32 i = 0; i < MCP_HUB_MAX_SERVERS && !s; ++i)
            if (!g_hub.servers[i].used) s = &g_hub.servers[i];
        if (s) {
            *s = {};
            s->used = s->local = true;
            strncpy_s(s->name, name, _TRUNCATE);
            s->core = core;
            s->status = MCP_READY;
            snprintf(s->message, sizeof(s->message), "%s %s (in-process)", core->name, core->version);
            hub_rebuild_locked();
            ok = true;
        }
    }
    ReleaseSRWLockExclusive(&g_hub.lock);
    if (ok) hub_notify();
    return ok;
}

bool mcp_hub_remove_local(const char* name) {
    if (!g_hub.ready || !name || !*name) return false;
    AcquireSRWLockExclusive(&g_hub.lock);
    HubServer* s = find_locked(name);
    const bool ok = s && s->local;
    if (ok) {
        *s = {};
        hub_rebuild_locked();
    }
    ReleaseSRWLockExclusive(&g_hub.lock);
    if (ok) hub_notify();
    return ok;
}

bool mcp_hub_start(const char* name) {
    char err[256];
    AcquireSRWLockExclusive(&g_hub.lock);
    HubServer* s = g_hub.ready ? find_locked(name) : nullptr;
    const bool ok = s && start_locked(s, err, sizeof(err));
    ReleaseSRWLockExclusive(&g_hub.lock);
    if (s) hub_notify();
    return ok;
}

bool mcp_hub_stop(const char* name) {
    AcquireSRWLockShared(&g_hub.lock);
    HubServer* s = g_hub.ready ? find_locked(name) : nullptr;
    const bool local = s && s->local;
    ReleaseSRWLockShared(&g_hub.lock);
    if (!s || local) return false;
    stop_server(s, false);
    hub_notify();
    return true;
}

bool mcp_hub_restart(const char* name) {
    return mcp_hub_stop(name) && mcp_hub_start(name);
}

u32 mcp_hub_server_count() {
    u32 n = 0;
    AcquireSRWLockShared(&g_hub.lock);
    for (u32 i = 0; i < MCP_HUB_MAX_SERVERS; ++i) n += g_hub.servers[i].used;
    ReleaseSRWLockShared(&g_hub.lock);
    return n;
}

static void fill_status(const HubServer* s, McpServerStatus* out) {
    *out = {};
    strncpy_s(out->name, s->name, _TRUNCATE);
    out->status = s->status;
    out->local = s->local;
    out->enabled = s->local || s->conf.enabled;
    out->tool_count = s->status != MCP_READY ? 0 : s->local ? s->core->tool_count : s->tools.tools.count;
    strncpy_s(out->message, s->message, _TRUNCATE);
    strncpy_s(out->protocol, s->protocol, _TRUNCATE);
}

bool mcp_hub_server_status(u32 i, McpServerStatus* out) {
    bool ok = false;
    AcquireSRWLockShared(&g_hub.lock);
    for (u32 k = 0, n = 0; k < MCP_HUB_MAX_SERVERS && !ok; ++k) {
        if (!g_hub.servers[k].used) continue;
        if (n++ == i) {
            fill_status(&g_hub.servers[k], out);
            ok = true;
        }
    }
    ReleaseSRWLockShared(&g_hub.lock);
    return ok;
}

bool mcp_hub_find_status(const char* name, McpServerStatus* out) {
    AcquireSRWLockShared(&g_hub.lock);
    const HubServer* s = find_locked(name);
    if (s) fill_status(s, out);
    ReleaseSRWLockShared(&g_hub.lock);
    return s != nullptr;
}

bool mcp_hub_stderr(const char* name, Vec<char>* out) {
    AcquireSRWLockShared(&g_hub.lock);
    const HubServer* s = find_locked(name);
    McpClient* c = s ? s->client : nullptr;
    if (c) mcp_client_addref(c);
    ReleaseSRWLockShared(&g_hub.lock);
    if (!c) return false;
    mcp_client_stderr(c, out);
    mcp_client_release(c);
    return true;
}

u32 mcp_hub_version() {
    return (u32)g_hub.version;
}

void mcp_hub_set_listener(void (*fn)(void* user), void* user) {
    AcquireSRWLockExclusive(&g_hub.lock);
    g_hub.listener = fn;
    g_hub.listener_user = user;
    ReleaseSRWLockExclusive(&g_hub.lock);
}
