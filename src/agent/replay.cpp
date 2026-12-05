// Replay transport: recording lookup and format sniffing (replay.h). The chunked feeding is in loop_stream.cpp.
#include "agent/replay.h"
#include "acct/accounts.h"
#include "zc/str.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static char s_replay_dir[1024];
static constexpr u32 REPLAY_MAX_N = 10000;
static constexpr u32 REPLAY_FILE_MAX = 64u * 1024 * 1024;

void agent_set_replay_dir(const char* dir) { str_copy(s_replay_dir, sizeof(s_replay_dir), dir ? dir : ""); }

bool replay_dir_for(const Account* a, char* out, u32 cap) {
    if (s_replay_dir[0]) return str_copy(out, cap, s_replay_dir) > 0;
    if (a && str_starts_with(a->base_url, "replay:") && a->base_url[7]) return str_copy(out, cap, a->base_url + 7) > 0;
    return false;
}

static bool read_file(const char* path8, Vec<char>* out) {
    wchar_t w[1100];
    if (!wide_from_utf8_trunc(w, ARRAY_COUNT(w), path8)) return false;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart <= REPLAY_FILE_MAX && vec_reserve(out, (u32)size.QuadPart + 1);
    if (ok) {
        DWORD got = 0;
        ok = ReadFile(h, out->data, (DWORD)size.QuadPart, &got, nullptr) && got == (DWORD)size.QuadPart;
        out->count = ok ? got : 0;
        out->data[out->count] = 0;
    }
    CloseHandle(h);
    return ok;
}

bool replay_load(const char* dir, u32 n, Vec<char>* out, char* err, u32 cap) {
    if (n > REPLAY_MAX_N) n = REPLAY_MAX_N;
    for (u32 i = n; i >= 1; --i) {
        char path[1100];
        snprintf(path, sizeof(path), "%s\\%u.sse", dir, i);
        out->count = 0;
        if (read_file(path, out)) return true;
    }
    snprintf(err, cap, "replay: no recording (%u.sse or lower) in %s", n, dir);
    return false;
}

u8 replay_sniff(const char* text, u32 len) {
    struct Sig { const char* needle; u8 provider; };
    static const Sig sigs[] = {
        { "message_start", PROV_ANTHROPIC },
        { "\"response.", PROV_OPENAI },
        { "chat.completion.chunk", PROV_COMPAT },
        { "\"candidates\"", PROV_GOOGLE },
    };
    const u32 window = len < 4096 ? len : 4096;
    for (const Sig& s : sigs) {
        const u32 nl = (u32)strlen(s.needle);
        for (u32 i = 0; i + nl <= window; ++i)
            if (!memcmp(text + i, s.needle, nl)) return s.provider;
    }
    return PROV_NONE;
}
