#pragma once
// Cross-session full-text search (Ctrl+Shift+F): pure transcript & JSONL message search using text/chat_search.h
// rules, plus multi-project directory scanning with cancellation and open-session snapshot overrides.
#include "llm/stream.h"
#include "llm/tool_pair.h"
#include "llm/tool_runs.h"
#include "project/session_store.h"
#include "text/chat_search.h"
#include "zc/json.h"
#include <atomic>

constexpr u32 SESSION_SEARCH_MAX_PER_CHAT = 64;     // snippet rows stored per session (total count still tracked)
constexpr u32 SESSION_SEARCH_MAX_TOTAL_HITS = 4096; // total snippet rows stored across all sessions

enum SessionHitKind : u8 {
    SHIT_USER = 0,          // user prompt markdown
    SHIT_ASSISTANT = 1,     // assistant reply markdown
    SHIT_TOOL = 2,          // tool call / tool run / tool result
    SHIT_ATTACHMENT = 3,    // attached file / document / image chip
    SHIT_NOTICE = 4,        // notice or app-note header
};

struct SessionHit {
    ChatMatch match;        // exact match location for chat_find_open_at
    u8 kind;                // SessionHitKind
    u8 pad[3];
    u16 hl_start, hl_end;   // highlight byte range inside `snippet`
    char snippet[220];      // single-line UTF-8 context snippet
};

struct SessionHitGroup {
    SessionHeader header;   // id, project, title, flags (SESSION_ARCHIVED / SESSION_PINNED), mtime_ms
    char project_name[128]; // display name ("Chats" or project name)
    u32 first_hit;          // slice into SessionSearchResult.hits
    u32 hit_count;          // stored snippet rows (<= SESSION_SEARCH_MAX_PER_CHAT)
    u32 total_matches;      // total message matches in this session (>= hit_count)
    bool title_matched;     // session title matched the query
    u16 title_hl_start;     // first match in header.title (when title_matched)
    u16 title_hl_end;
};

struct SessionSearchResult {
    Vec<SessionHitGroup> groups;    // sorted newest mtime_ms first
    Vec<SessionHit> hits;
    u32 total_matches;              // sum of group total_matches (+ 1 per title-only group)
    u32 sessions_scanned;
    bool truncated;                 // hit SESSION_SEARCH_MAX_TOTAL_HITS
};

void session_search_result_clear(SessionSearchResult* r);
void session_search_result_free(SessionSearchResult* r);

// Reusable per-worker scratch buffers so scanning hundreds of sessions makes minimal allocations.
struct SessionSearchScratch {
    JsonDoc json;
    MdDoc md;
    Vec<char> md_buf;
    Vec<char> line_clean;
    Transcript tr;
    Vec<ToolRun> runs;
    Vec<ToolPairPart> pair_in;
    Vec<u32> pair_out;
    Vec<ChatMatch> tmp;
};

void session_search_scratch_free(SessionSearchScratch* sc);

// Snapshot of an open session taken under sess_lock_read on the UI thread (omits base64 image/opaque payloads).
struct SessionOpenSnap {
    SessionHeader header;
    Transcript tr;
    StreamAccum live;
    bool has_live;
    bool running;
};

void session_open_snap_capture(SessionOpenSnap* dst, const SessionHeader* hdr,
                               const Transcript* tr, const StreamAccum* live, bool running);
void session_open_snap_free(SessionOpenSnap* s);

struct SessionProjectDesc {
    char id[20];
    char name[128];
};

struct SessionSearchOpts {
    const char* query;
    u32 query_len;
    bool case_sensitive;
    bool whole_word;
    bool include_archived;              // default true (Config.search_archived)
    const SessionProjectDesc* projects; // CHATS_ID + user projects
    u32 project_count;
    const SessionOpenSnap* open_snaps;  // currently open in-memory sessions
    u32 open_snap_count;
    const std::atomic<u64>* cancel_gen; // aborts early when *cancel_gen != expected_gen
    u64 expected_gen;
};

// Pure: parses JSONL session text while stripping multi-MB "data" / "opaque" blobs for fast search.
bool session_parse_search_jsonl(const char* text, u64 len, SessionHeader* h, Transcript* t, SessionSearchScratch* sc);

// Pure: searches one session's title, transcript, and optional live stream, appending to `out` when matched.
void session_search_transcript(const SessionHeader* hdr, const char* project_name,
                               const Transcript* tr, const StreamAccum* live, bool running,
                               const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                               SessionSearchScratch* sc, SessionSearchResult* out);

// Scans all sessions across `opts->projects` (+ unsaved open_snaps), skipping archived chats when
// !opts->include_archived, and sorts matching groups newest first. Returns false if cancelled.
bool session_search_all(const SessionSearchOpts* opts, SessionSearchScratch* sc, SessionSearchResult* out);
