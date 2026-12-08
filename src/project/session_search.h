#pragma once
// Cross-session full-text search (Ctrl+Shift+F), pure part: a session is turned once into a SessionSearchDoc (every
// string the chat view draws that search looks at, with its exact ChatMatch location; text/chat_search.h rules), and
// each query only scans those docs. project/session_index.h caches the docs of all sessions on disk.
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

enum SearchAffix : u8 { AFFIX_NONE = 0, AFFIX_PREFIX = 1, AFFIX_SUFFIX = 2 };

// One searchable string of a session: matches inside it get location (msg, part, sub, block); the snippet shows
// it with an optional fixed prefix / suffix (a tool row's "name: " before its argument summary).
struct SearchTarget {
    u32 msg, part, block;
    u8 sub;                 // ChatMatchSub
    u8 kind;                // SessionHitKind
    u8 affix;               // SearchAffix
    u8 pad;
    u32 text, text_len;     // byte range in SessionSearchDoc.text
    u32 affix_off, affix_len;
};

struct SessionSearchDoc {
    Vec<SearchTarget> targets;      // in the order hits are listed (top to bottom as drawn)
    Vec<char> text;
    bool has_content;               // transcript messages or a live stream (untitled empty sessions are skipped)
};

void session_doc_free(SessionSearchDoc* d);

// Reusable per-thread scratch buffers so building hundreds of docs makes minimal allocations.
struct SessionSearchScratch {
    JsonDoc json;
    MdDoc md;
    Vec<char> md_buf;
    Vec<u32> leaves;
    Vec<char> line_clean;
    Transcript tr;
    Vec<ToolRun> runs;
    Vec<ToolPairPart> pair_in;
    Vec<u32> pair_out;
    Vec<const char*> call_ids;
    Vec<ChatMatch> tmp;
    SessionSearchDoc doc;
};

void session_search_scratch_free(SessionSearchScratch* sc);

// Snapshot of an open session taken under sess_lock_read on the UI thread (omits base64 image/opaque payloads and
// the unsearched tool output / thinking text).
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
    const SessionOpenSnap* open_snaps;  // currently open in-memory sessions (session_search_all only)
    u32 open_snap_count;
    const std::atomic<u64>* cancel_gen; // aborts early when *cancel_gen != expected_gen
    u64 expected_gen;
};

// Pure: parses JSONL session text while dropping what search never looks at (multi-MB "data" / "opaque" blobs,
// tool output and thinking text) so a scan stays fast.
bool session_parse_search_jsonl(const char* text, u64 len, SessionHeader* h, Transcript* t, SessionSearchScratch* sc);

// Pure: builds the searchable doc of one session's transcript and optional live stream (`running`: the session's
// turn is in progress, which changes tool-run labels).
void session_doc_build(const Transcript* tr, const StreamAccum* live, bool running, SessionSearchScratch* sc,
                       SessionSearchDoc* doc);

// Pure: searches `hdr`'s title and `doc`, appending a group (and its hits) to `out` when anything matched.
void session_doc_search(const SessionSearchDoc* doc, const SessionHeader* hdr, const char* project_name,
                        const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                        Vec<ChatMatch>* tmp, SessionSearchResult* out);

// Pure: session_doc_build + session_doc_search in one go (through sc->doc).
void session_search_transcript(const SessionHeader* hdr, const char* project_name,
                               const Transcript* tr, const StreamAccum* live, bool running,
                               const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                               SessionSearchScratch* sc, SessionSearchResult* out);

// Orders groups newest first (the order results are shown in).
void session_search_sort_groups(SessionSearchResult* out);
