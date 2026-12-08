#pragma once
// Sessions as JSONL files: <data dir>\sessions\<project id>\<session id>.jsonl (DESIGN.md §13).
//
// Line 1, the header: {"v":1,"id","project","title","created","account","model","effort","mode","pinned","archived"}
// (the two flags only when true).
// Then one line per committed message (llm/transcript.h, lossless for valid UTF-8):
//   {"role":"user|assistant","provider","account","model","time","stop","usage":{"input","output","cache_read",
//    "cache_write","reasoning"},"parts":[{"kind","flags","provider","text","id","name","args","opaque","data"}]}
// Enums are written as names; empty strings / zero numbers are omitted. Reading ignores unknown fields, skips
// malformed lines (a torn last line after a crash, hand edits) and lines over SESSION_LINE_MAX.
//
// The session list and file operations are for the UI thread; session_append may run on the session's agent worker
// as long as nobody rewrites the same session at the same time.
#include "zc/vec.h"
#include "llm/transcript.h"

constexpr u32 SESSION_ID_CAP = 32;
constexpr u32 SESSION_LINE_MAX = 64 * 1024 * 1024;     // one message line (big base64 images fit)
constexpr u64 SESSION_FILE_MAX = 1024ull * 1024 * 1024;

enum SessionFlag : u8 { SESSION_PINNED = 1, SESSION_ARCHIVED = 2 };

struct SessionHeader {
    char id[SESSION_ID_CAP];        // "20261204-153012-a1b2c3" (local time + random)
    char project[20];               // project id
    char title[256];
    u64 created_ms;
    u32 account;
    char model[64];
    u8 effort;                      // Effort; EFF_DEFAULT = none
    char mode[32];                  // permission mode name
    u8 flags;                       // SessionFlag: shown pinned / archived in the session lists
    u64 mtime_ms;                   // session_list only: file time
    u64 file_size;                  // session_list only: file size in bytes
};

// ---- pure serialization (session_store_json.cpp) ----
void session_write_header(Vec<char>* out, const SessionHeader* h);              // one line incl. '\n'
void session_write_msg(Vec<char>* out, const Transcript* t, u32 msg);           // one line incl. '\n'
bool session_parse_header(const char* line, u32 len, SessionHeader* h);
// Appends one message to `t`; false (t unchanged) when the line is malformed.
bool session_parse_msg(Transcript* t, const char* line, u32 len);
// Whole file text: header + messages. False only when the header is unusable.
bool session_parse(const char* text, u64 len, SessionHeader* h, Transcript* t);

// ---- files (session_store.cpp) ----
void session_new_id(char out[SESSION_ID_CAP]);
bool session_path(const char* project, const char* id, char* out, u32 cap);
// Writes a new session file for h->project. Fills h->id (when empty) and h->created_ms (when 0). False when the id
// is taken or bad.
bool session_create(SessionHeader* h);
// Appends message `msg` of `t` as one line and flushes it (call when a message is committed).
bool session_append(const SessionHeader* h, const Transcript* t, u32 msg);
// Loads header + transcript (t is cleared first). False when missing or the header is unusable.
bool session_load(const char* project, const char* id, SessionHeader* h, Transcript* t);
// Atomic rewrite: header + the first `keep` messages of `t` (rewind; also any header change with a loaded transcript).
bool session_rewrite(const SessionHeader* h, const Transcript* t, u32 keep);
// Atomic rename without loading the messages: only the header line is replaced.
bool session_set_title(const char* project, const char* id, const char* title);
// Same for the SessionFlag bits.
bool session_set_flags(const char* project, const char* id, u8 flags);
// Headers of every session of a project, newest file first (reads only the first line of each file).
bool session_list(const char* project, Vec<SessionHeader>* out);
// Moves a session file to another project (same id; the header's project is rewritten, the file time kept). False
// when it is missing, the target already has that id or from == to; nothing changes then.
bool session_move(const char* from, const char* to, const char* id);
bool session_delete(const char* project, const char* id);
