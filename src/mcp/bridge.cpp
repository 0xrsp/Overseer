// stdio <-> named pipe relay for `ade.exe --mcp-bridge` (see bridge.h). Connection, owner check and the flush trick
// follow peregrine's src/mcp/host.cpp bridge; the relay here is byte-exact (no reframing outside the flush wait).
#include "mcp/bridge.h"
#include "core/vec.h"
#include "mcp/server.h"
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <stdio.h>
#include <string.h>

namespace {

constexpr u32 BUF = 64 * 1024;
constexpr u32 MAX_LINE = 16u * 1024 * 1024;

struct Relay {
    HANDLE in, out, prd, pwr;
    volatile LONG flushing;     // stdin ended, flush request sent: look for its answer
    volatile LONG out_broken;   // stdout or the pipe can't be written any more
    char flush_id[64];
};

// Works for overlapped and synchronous handles alike (a synchronous handle completes inside the call).
bool io(HANDLE h, void* buf, u32 len, bool write, HANDLE ev, u32* done) {
    OVERLAPPED ov = {};
    ov.hEvent = ev;
    ResetEvent(ev);
    DWORD n = 0;
    BOOL ok = write ? WriteFile(h, buf, len, &n, &ov) : ReadFile(h, buf, len, &n, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResult(h, &ov, &n, TRUE);
    *done = n;
    return ok && (n || write);
}

bool write_all(HANDLE h, const char* p, u32 n, HANDLE ev) {
    while (n) {
        u32 put = 0;
        if (!io(h, (void*)p, n, true, ev, &put) || !put) return false;
        p += put;
        n -= put;
    }
    return true;
}

}  // namespace

// pipe -> stdout. Byte-exact; once flushing, complete lines are checked for the flush answer (not forwarded).
static DWORD WINAPI pipe_to_out(void* arg) {
    Relay* r = (Relay*)arg;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE wev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    char* buf = (char*)malloc(BUF);
    Vec<char> line = {};
    bool at_start = true, pass = false, done = false;
    while (buf && ev && wev && !done) {
        u32 got = 0;
        if (!io(r->prd, buf, BUF, false, ev, &got)) break;
        u32 i = 0;
        while (i < got && !done) {
            if (!InterlockedCompareExchange(&r->flushing, 0, 0)) {
                if (!write_all(r->out, buf + i, got - i, wev)) done = true;
                at_start = buf[got - 1] == '\n';
                break;
            }
            const char* nl = (const char*)memchr(buf + i, '\n', got - i);
            const u32 end = nl ? (u32)(nl - buf) + 1 : got;
            if (!at_start || pass) {        // the rest of a line that started before flushing / was too long
                if (!write_all(r->out, buf + i, end - i, wev)) done = true;
                at_start = nl != nullptr;
                pass = pass && !nl;
                i = end;
                continue;
            }
            const u32 body_end = nl ? end - 1 : end;
            if (line.count + (body_end - i) > MAX_LINE) {
                if (line.count && !write_all(r->out, line.data, line.count, wev)) done = true;
                line.count = 0;
                pass = true;
                continue;
            }
            if (body_end > i && !vec_append(&line, buf + i, body_end - i)) {
                pass = true;
                continue;
            }
            i = end;
            if (!nl) break;
            const bool flush_reply = line.count && vec_push(&line, (char)0) && strstr(line.data, r->flush_id);
            if (line.count && line.data[line.count - 1] == 0) --line.count;
            if (flush_reply) {
                done = true;
            } else {
                if (line.count && !write_all(r->out, line.data, line.count, wev)) done = true;
                if (!write_all(r->out, "\n", 1, wev)) done = true;
            }
            line.count = 0;
            at_start = true;
        }
    }
    if (!done && line.count) write_all(r->out, line.data, line.count, wev);    // pipe ended mid-line
    vec_free(&line);
    free(buf);
    if (ev) CloseHandle(ev);
    if (wev) CloseHandle(wev);
    return 0;
}

// stdin -> pipe; at the end of stdin, sends the flush request.
static DWORD WINAPI in_to_pipe(void* arg) {
    Relay* r = (Relay*)arg;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    char* buf = (char*)malloc(BUF);
    bool last_nl = true;
    bool broken = !buf || !ev;
    while (!broken) {
        DWORD got = 0;
        if (!ReadFile(r->in, buf, BUF, &got, nullptr) || !got) break;
        if (!write_all(r->pwr, buf, got, ev)) broken = true;
        last_nl = buf[got - 1] == '\n';
    }
    if (!broken) {
        char msg[160];
        const int n = snprintf(msg, sizeof(msg), "%s{\"jsonrpc\":\"2.0\",\"id\":\"%s\",\"method\":\"ade/flush\"}\n",
                               last_nl ? "" : "\n", r->flush_id);
        InterlockedExchange(&r->flushing, 1);
        if (n <= 0 || !write_all(r->pwr, msg, (u32)n, ev)) broken = true;
    }
    if (broken) InterlockedExchange(&r->out_broken, 1);
    free(buf);
    if (ev) CloseHandle(ev);
    return 0;
}

// Cancels a thread's blocking read (synchronous or overlapped) until it has returned.
static void stop_thread(HANDLE t, HANDLE h) {
    while (WaitForSingleObject(t, 20) == WAIT_TIMEOUT) {
        CancelSynchronousIo(t);
        CancelIoEx(h, nullptr);
    }
}

int mcp_bridge_relay(void* in, void* out, void* pipe_rd, void* pipe_wr, u32 flush_ms) {
    Relay r = {};
    r.in = in;
    r.out = out;
    r.prd = pipe_rd;
    r.pwr = pipe_wr;
    u64 rnd[2] = {};
    if (BCryptGenRandom(nullptr, (PUCHAR)rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER q = {};
        QueryPerformanceCounter(&q);
        rnd[0] = ((u64)GetCurrentProcessId() << 32) ^ GetTickCount64();
        rnd[1] = (u64)q.QuadPart ^ (u64)(uintptr_t)&r;
    }
    snprintf(r.flush_id, sizeof(r.flush_id), "ade-flush-%016llx%016llx", (unsigned long long)rnd[0], (unsigned long long)rnd[1]);
    HANDLE a = CreateThread(nullptr, 0, pipe_to_out, &r, 0, nullptr);
    HANDLE b = a ? CreateThread(nullptr, 0, in_to_pipe, &r, 0, nullptr) : nullptr;
    if (!a || !b) {
        if (a) stop_thread(a, pipe_rd);
        if (a) CloseHandle(a);
        return 1;
    }
    HANDLE hs[2] = { a, b };
    const DWORD first = WaitForMultipleObjects(2, hs, FALSE, INFINITE);
    if (first == WAIT_OBJECT_0) {               // the pipe side ended: stop reading stdin
        stop_thread(b, in);
    } else {                                    // stdin ended: wait (bounded) for the flush answer
        if (!r.flushing || r.out_broken || WaitForSingleObject(a, flush_ms) == WAIT_TIMEOUT) stop_thread(a, pipe_rd);
    }
    WaitForSingleObject(a, INFINITE);
    WaitForSingleObject(b, INFINITE);
    CloseHandle(a);
    CloseHandle(b);
    return 0;
}

// ---- entry ----

static bool token_sid(TOKEN_INFORMATION_CLASS cls, u8* buf, DWORD cap, PSID* out) {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    DWORD n = 0;
    const bool ok = GetTokenInformation(tok, cls, buf, cap, &n) != 0;
    CloseHandle(tok);
    if (!ok) return false;
    *out = cls == TokenUser ? ((TOKEN_USER*)buf)->User.Sid : ((TOKEN_OWNER*)buf)->Owner;
    return true;
}

// The pipe must have been created by this user (its owner is our user or our token's default owner).
static bool pipe_owned_by_us(HANDLE pipe) {
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS)
        return false;
    u8 ub[512], ob[512];
    PSID user = nullptr, def_owner = nullptr;
    const bool match = owner && ((token_sid(TokenUser, ub, sizeof(ub), &user) && EqualSid(owner, user)) ||
                                 (token_sid(TokenOwner, ob, sizeof(ob), &def_owner) && EqualSid(owner, def_owner)));
    if (sd) LocalFree(sd);
    return match;
}

static void err_out(const char* msg) {
    DWORD put = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), msg, (DWORD)strlen(msg), &put, nullptr);
}

bool mcp_bridge_caller_line(int argc, wchar_t** argv, char* out, u32 cap) {
    if (cap) out[0] = 0;
    const wchar_t* tok = nullptr;
    for (int i = 0; i + 1 < argc; ++i)
        if (!wcscmp(argv[i], L"--mcp-caller")) tok = argv[i + 1];
    if (!tok) return true;
    char t[72];
    u32 n = 0;
    for (; tok[n] && n < sizeof(t) - 1; ++n) {
        if (tok[n] > 0x7F) return false;
        t[n] = (char)tok[n];
    }
    t[n] = 0;
    if (tok[n] || !mcp_caller_token_ok(t)) return false;
    const int k = snprintf(out, cap, "{\"jsonrpc\":\"2.0\",\"method\":\"ade/caller\",\"params\":{\"token\":\"%s\"}}\n", t);
    return k > 0 && (u32)k < cap;
}

int mcp_bridge_main(int argc, wchar_t** argv) {
    const wchar_t* name = nullptr;
    for (int i = 0; i + 1 < argc; ++i)
        if (!wcscmp(argv[i], L"--mcp-bridge")) name = argv[i + 1];
    if (!name || wcsncmp(name, L"\\\\.\\pipe\\", 9) || wcslen(name) > 256) {
        err_out("ade: --mcp-bridge needs a pipe name (\\\\.\\pipe\\...)\n");
        return 1;
    }
    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD e = 0;
    for (u32 tries = 0; tries < 20; ++tries) {
        pipe = CreateFileW(name, GENERIC_READ | GENERIC_WRITE | READ_CONTROL, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, nullptr);
        e = pipe == INVALID_HANDLE_VALUE ? GetLastError() : 0;
        if (e == ERROR_PIPE_BUSY) WaitNamedPipeW(name, 500);
        else if (e == ERROR_FILE_NOT_FOUND && tries < 10) Sleep(50);     // between two instances of a busy host
        else break;
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        char msg[600];
        snprintf(msg, sizeof(msg), "ade: can't connect to %ls (error %lu): is the app running?\n", name, e);
        err_out(msg);
        return 1;
    }
    if (!pipe_owned_by_us(pipe)) {
        err_out("ade: refusing the MCP pipe: it isn't owned by the current user\n");
        CloseHandle(pipe);
        return 1;
    }
    // Which app session this harness serves (the ade chat tools need to know their caller): one notification first.
    char line[160];
    if (!mcp_bridge_caller_line(argc, argv, line, sizeof(line))) {
        err_out("ade: --mcp-caller needs 1-64 lower-case hex digits\n");
        CloseHandle(pipe);
        return 1;
    }
    if (line[0]) {
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        const bool ok = ev && write_all(pipe, line, (u32)strlen(line), ev);
        if (ev) CloseHandle(ev);
        if (!ok) {
            err_out("ade: the MCP pipe closed\n");
            CloseHandle(pipe);
            return 1;
        }
    }
    const int rc = mcp_bridge_relay(GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), pipe, pipe);
    CloseHandle(pipe);
    return rc;
}
