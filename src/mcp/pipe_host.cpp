// Named-pipe MCP host (see pipe_host.h). Listener / client-thread / stop logic adapted from peregrine's
// src/mcp/host.cpp, made per instance (one host per in-process server).
#include "mcp/pipe_host.h"
#include "zc/str.h"
#include "mcp/jsonrpc.h"
#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr u32 MAX_CLIENTS = 16;
constexpr u32 PIPE_BUF = 64 * 1024;

struct HostClient {
    McpPipeHost* host;
    HANDLE pipe;
    HANDLE thread;
};
}  // namespace

struct McpPipeHost {
    const McpServerCore* core;
    wchar_t name[128];
    PSECURITY_DESCRIPTOR sd;
    HANDLE listener;
    volatile LONG stop;
    volatile LONG active;
    SRWLOCK lock;
    HostClient clients[MAX_CLIENTS];
};

// Mandatory label at our own integrity level, no read / write up: without one the pipe counts as medium, so an
// elevated app would take requests from every non-elevated process of the user, and low-integrity processes could
// still open it for reading (taking a pipe instance). "" below medium (nothing to raise).
static const wchar_t* own_label(HANDLE tok) {
    u8 buf[128];
    DWORD n = 0;
    if (!GetTokenInformation(tok, TokenIntegrityLevel, buf, sizeof(buf), &n)) return L"S:(ML;;NWNR;;;ME)";
    PSID sid = ((TOKEN_MANDATORY_LABEL*)buf)->Label.Sid;
    const DWORD rid = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    if (rid >= SECURITY_MANDATORY_SYSTEM_RID) return L"S:(ML;;NWNR;;;SI)";
    if (rid >= SECURITY_MANDATORY_HIGH_RID) return L"S:(ML;;NWNR;;;HI)";
    if (rid >= SECURITY_MANDATORY_MEDIUM_RID) return L"S:(ML;;NWNR;;;ME)";
    return L"";
}

static bool user_sddl(wchar_t* out, u32 cap) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    u8 buf[512];
    DWORD n = 0;
    const bool ok = GetTokenInformation(tok, TokenUser, buf, sizeof(buf), &n) != 0;
    const wchar_t* label = ok ? own_label(tok) : L"";
    CloseHandle(tok);
    wchar_t* sid = nullptr;
    if (!ok || !ConvertSidToStringSidW(((TOKEN_USER*)buf)->User.Sid, &sid)) return false;
    _snwprintf_s(out, cap, _TRUNCATE, L"D:P(A;;GA;;;%s)%s", sid, label);
    LocalFree(sid);
    return true;
}

static HANDLE new_instance(McpPipeHost* h, bool first) {
    SECURITY_ATTRIBUTES sa = { sizeof(sa), h->sd, FALSE };
    const DWORD open_mode = PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0);
    return CreateNamedPipeW(h->name, open_mode, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                            PIPE_UNLIMITED_INSTANCES, PIPE_BUF, PIPE_BUF, 0, &sa);
}

static bool write_all(HANDLE h, const char* p, u32 n) {
    while (n) {
        DWORD put = 0;
        if (!WriteFile(h, p, n, &put, nullptr) || !put) return false;
        p += put;
        n -= put;
    }
    return true;
}

namespace {
struct ClientState {
    McpPipeHost* host;
    HANDLE pipe;
    McpServerSession session;
    Vec<char> reply;
    bool broken;
};
}  // namespace

static void client_line(void* user, const char* line, u32 len) {
    ClientState* st = (ClientState*)user;
    if (st->host->stop || st->broken) return;
    st->reply.count = 0;
    mcp_server_handle(st->host->core, &st->session, line, len, &st->reply);
    if (st->reply.count && !write_all(st->pipe, st->reply.data, st->reply.count)) st->broken = true;
}

static DWORD WINAPI client_thread(void* arg) {
    HostClient* c = (HostClient*)arg;
    McpPipeHost* h = c->host;
    ClientState st = {};
    st.host = h;
    st.pipe = c->pipe;
    InterlockedIncrement(&h->active);
    JrpcLines lines = {};
    char* buf = (char*)malloc(PIPE_BUF);
    while (buf && !h->stop && !st.broken) {
        DWORD n = 0;
        if (!ReadFile(c->pipe, buf, PIPE_BUF, &n, nullptr) || !n) break;
        jrpc_lines_feed(&lines, buf, n, client_line, &st);
    }
    free(buf);
    jrpc_lines_free(&lines);
    vec_free(&st.reply);
    FlushFileBuffers(c->pipe);
    DisconnectNamedPipe(c->pipe);
    AcquireSRWLockExclusive(&h->lock);
    CloseHandle(c->pipe);
    c->pipe = nullptr;
    ReleaseSRWLockExclusive(&h->lock);
    InterlockedDecrement(&h->active);
    return 0;
}

// `first` is the instance mcp_pipe_host_start created, so the pipe exists as soon as start returns.
namespace {
struct ListenArg {
    McpPipeHost* h;
    HANDLE first;
};
}  // namespace

static DWORD WINAPI listener_thread(void* arg) {
    ListenArg a = *(ListenArg*)arg;
    free(arg);
    McpPipeHost* h = a.h;
    HANDLE p = a.first;
    while (!h->stop) {
        if (!p) p = new_instance(h, false);
        if (p == INVALID_HANDLE_VALUE) break;
        const bool connected = ConnectNamedPipe(p, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
        if (h->stop || !connected) {
            CloseHandle(p);
            p = nullptr;
            continue;
        }
        HostClient* slot = nullptr;
        AcquireSRWLockExclusive(&h->lock);
        for (u32 i = 0; i < MAX_CLIENTS && !slot; ++i) {
            HostClient* c = &h->clients[i];
            if (c->thread && !c->pipe) {        // finished: reuse the slot
                WaitForSingleObject(c->thread, INFINITE);
                CloseHandle(c->thread);
                c->thread = nullptr;
            }
            if (!c->thread) slot = c;
        }
        if (slot) {
            slot->host = h;
            slot->pipe = p;
            slot->thread = CreateThread(nullptr, 0, client_thread, slot, 0, nullptr);
            if (!slot->thread) {
                slot->pipe = nullptr;
                CloseHandle(p);
            }
        } else {
            CloseHandle(p);                     // too many clients
        }
        ReleaseSRWLockExclusive(&h->lock);
        p = nullptr;
    }
    if (p && p != INVALID_HANDLE_VALUE) CloseHandle(p);
    return 0;
}

McpPipeHost* mcp_pipe_host_start(const McpServerCore* core, char* name_out, u32 cap) {
    u8 rnd[16];
    wchar_t sddl[256];
    if (!core || BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0 || !user_sddl(sddl, 256))
        return nullptr;
    McpPipeHost* h = (McpPipeHost*)calloc(1, sizeof(McpPipeHost));
    if (!h) return nullptr;
    h->core = core;
    InitializeSRWLock(&h->lock);
    wchar_t hex[33];
    for (u32 i = 0; i < 16; ++i) _snwprintf_s(hex + i * 2, 3, _TRUNCATE, L"%02x", rnd[i]);
    _snwprintf_s(h->name, ARRAY_COUNT(h->name), _TRUNCATE, L"\\\\.\\pipe\\multi-acc-ade-mcp-%lu-%s", GetCurrentProcessId(), hex);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &h->sd, nullptr)) {
        free(h);
        return nullptr;
    }
    HANDLE first = new_instance(h, true);
    ListenArg* a = (ListenArg*)malloc(sizeof(ListenArg));
    if (first == INVALID_HANDLE_VALUE || !a) {
        if (first != INVALID_HANDLE_VALUE) CloseHandle(first);
        free(a);
        LocalFree(h->sd);
        free(h);
        return nullptr;
    }
    a->h = h;
    a->first = first;
    h->listener = CreateThread(nullptr, 0, listener_thread, a, 0, nullptr);
    if (!h->listener) {
        CloseHandle(first);
        free(a);
        LocalFree(h->sd);
        free(h);
        return nullptr;
    }
    if (name_out) utf8_from_wide_trunc(name_out, cap, h->name);
    return h;
}

void mcp_pipe_host_stop(McpPipeHost* h) {
    if (!h) return;
    InterlockedExchange(&h->stop, 1);
    // Unblock ConnectNamedPipe with throwaway connections until the listener has seen the flag.
    while (WaitForSingleObject(h->listener, 0) == WAIT_TIMEOUT) {
        HANDLE t = CreateFileW(h->name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
        if (t != INVALID_HANDLE_VALUE) CloseHandle(t);
        WaitForSingleObject(h->listener, 20);
    }
    CloseHandle(h->listener);
    // Clients block in ReadFile: cancel until each thread has left (a cancel between two reads is lost).
    for (u32 i = 0; i < MAX_CLIENTS; ++i) {
        HostClient* c = &h->clients[i];
        if (!c->thread) continue;
        while (WaitForSingleObject(c->thread, 20) == WAIT_TIMEOUT) CancelSynchronousIo(c->thread);
        CloseHandle(c->thread);
        c->thread = nullptr;
    }
    LocalFree(h->sd);
    free(h);
}

u32 mcp_pipe_host_clients(McpPipeHost* h) {
    return h ? (u32)h->active : 0;
}
