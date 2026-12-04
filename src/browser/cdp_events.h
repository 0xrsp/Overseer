#pragma once
// Agent views over a tab's CDP event ring (pure). Input: the JSON lines cdp_events_read appends (app/cef_browser.h):
//   {"seq":N,"tab":T,"time":unix_ms,"method":"X.y","params":{...}}      (truncated params: "params":null)
// Lines are in seq order. Everything here is bounded and skips malformed lines.
#include "core/vec.h"

struct CdpEventLine {
    u64 seq;
    i64 time_ms;
    char method[56];
    const char* params;         // raw JSON text of params ("null" when truncated)
    u32 params_len;
};

// Next line from *pos (advanced). False at the end.
bool cdp_event_next(const char* buf, u32 len, u32* pos, CdpEventLine* out);

// ---- console ----

enum ConsoleLevel : u8 { CON_DEBUG, CON_INFO, CON_WARNING, CON_ERROR };
// "debug" / "all", "info" / "log", "warning" / "warn", "error" → level; false otherwise.
bool console_level_parse(const char* s, u8* out);

struct ConsoleSummary {
    u32 shown;                  // lines written (a run of identical messages counts once)
    u32 omitted;                // messages over the byte budget
    u32 filtered;               // below the level
    u32 errors, warnings;       // among the events after `after_seq` (any level filter)
    u64 last_seq;               // highest console event seq seen (unchanged when none)
};

// Console messages (Runtime.consoleAPICalled, Runtime.exceptionThrown, Log.entryAdded) with seq > after_seq and
// level >= min_level, one per line ("[error] … (url:line)"), identical consecutive messages folded into one line
// with " (×N)". At most `max_bytes` of lines: later messages are counted in `omitted`.
// Pass the whole ring (not only events after after_seq): Chromium replays a page's earlier messages when it comes
// back from the back / forward cache; a message with the timestamp and text of an earlier one is skipped.
void console_collect(const char* events, u32 len, u64 after_seq, u8 min_level, u32 max_bytes, Vec<char>* out,
                     ConsoleSummary* sum);

// ---- network ----

struct NetSummary {
    u32 shown;                  // request lines written
    u32 total;                  // requests started after after_seq
    u32 failed;                 // of those: failed or status >= 400
    u64 last_seq;               // highest network event seq seen
};

// Requests started after `after_seq` (later events of older requests are ignored), one line each as
// net_log_format writes them (browser/cdp_format.h), oldest first. failures_only: failed or status >= 400.
// At most `max_bytes`; the rest is summarized in one line.
void net_collect(const char* events, u32 len, u64 after_seq, bool failures_only, u32 max_bytes, Vec<char>* out,
                 NetSummary* sum);

// Requests started after `after_seq` that are neither finished nor failed (EventSource streams excluded).
u32 net_pending(const char* events, u32 len, u64 after_seq);

// Seq of the newest main-frame Page.frameNavigated (0 when none).
u64 cdp_last_main_navigation(const char* events, u32 len);

// ---- page lifecycle ----

// Page.javascriptDialogOpening after `after_seq`: the newest one's type ("alert", "confirm", "prompt",
// "beforeunload") and message (bounded). False when none.
bool cdp_dialog_opened(const char* events, u32 len, u64 after_seq, char* type, u32 type_cap, char* msg, u32 msg_cap,
                       u64* seq);
// A main-frame load finished after `after_seq` (Page.loadEventFired).
bool cdp_load_fired(const char* events, u32 len, u64 after_seq);
// A main-frame document request after `after_seq` failed (Network.loadingFailed of a Document request started
// after after_seq): its errorText (e.g. "net::ERR_CONNECTION_REFUSED"). False when none failed.
bool cdp_document_failed(const char* events, u32 len, u64 after_seq, char* err, u32 cap);
