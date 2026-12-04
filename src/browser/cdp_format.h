#pragma once
// Text for the agent from CDP events (pure): console lines and a request log.
#include "core/vec.h"

// Runtime.consoleAPICalled / Runtime.exceptionThrown / Log.entryAdded params → one line appended to `out` (no
// newline), e.g. "[error] Failed to load config {…} (http://localhost:5173/src/app.js:12)". False (nothing
// appended) for other methods or malformed params. Lines are cut at ~2000 bytes.
bool cdp_format_console(const char* method, const char* params, u32 len, Vec<char>* out);

// Request log built from Network.* events, bounded (oldest entries dropped).
constexpr u32 NET_LOG_MAX = 256;
struct NetEntry {
    char id[48];                // requestId
    char method[12];
    char type[20];              // Document, Script, XHR, Fetch, ...
    char url[512];
    char error[96];             // loadingFailed errorText
    u32 status;                 // 0 until the response
    u64 bytes;                  // encodedDataLength at loadingFinished
    bool finished, failed, canceled;
};
struct NetLog {
    NetEntry e[NET_LOG_MAX];
    u32 head, count;            // ring
};

// Feeds one event (Network.requestWillBeSent / responseReceived / loadingFinished / loadingFailed); others are
// ignored. Returns true when the log changed.
bool net_log_event(NetLog* log, const char* method, const char* params, u32 len);
// One line per request, oldest first: "GET 200 https://x/app.js (Script, 1234 B)", "POST pending https://x/api",
// "GET failed net::ERR_CONNECTION_REFUSED http://localhost:3000/". failures_only: status >= 400 or failed.
void net_log_format(const NetLog* log, bool failures_only, Vec<char>* out);
// Requests neither finished nor failed (for "network idle" waits).
u32 net_log_pending(const NetLog* log);
