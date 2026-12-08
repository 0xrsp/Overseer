#pragma once
// In-memory search index for Search all chats (Ctrl+Shift+F): one SessionSearchDoc per saved session, rebuilt only
// when its file's time or size changed (in parallel on the job workers), plus the docs of open sessions keyed by a
// content hash. A query then only scans the docs: no file is read or parsed while typing. One thread owns an index.
#include "project/session_search.h"
#include "zc/hashmap.h"

struct SessionIndexEntry {
    SessionHeader header;       // from session_list: title, flags, mtime_ms, file_size
    bool parsed;                // the file could be read and parsed
    u32 seen;                   // refresh generation that last listed it
    SessionSearchDoc doc;
};

struct SessionIndexProject {
    SessionProjectDesc desc;
    u32 first, count;           // slice of SessionIndex.order (newest first)
};

struct SessionIndexOpen {
    char project[20];
    char id[SESSION_ID_CAP];
    u64 key;                    // session_open_key the doc was built from
    SessionHeader header;
    bool running;
    SessionSearchDoc doc;
};

struct SessionIndex {
    Vec<SessionIndexEntry> entries;
    HashMap by_id;              // hash of "project/id" -> entry index
    Vec<u32> order;             // entry indices, project by project
    Vec<SessionIndexProject> projects;
    Vec<SessionIndexOpen> open;
    u32 gen;
    u32 rebuilt;                // docs the last refresh (re)built
};

// Re-lists the session folders of `projects` and rebuilds the docs of new and changed files; drops removed ones.
void session_index_refresh(SessionIndex* ix, const SessionProjectDesc* projects, u32 count);

// An open session: `snap` is its fresh snapshot, or null when the index already has a doc built from `key`.
struct SessionIndexOpenIn {
    char project[20];
    char id[SESSION_ID_CAP];
    u64 key;
    const SessionOpenSnap* snap;
};

// Replaces the set of open sessions: builds docs from the snapshots, keeps the cached ones, drops the rest.
void session_index_set_open(SessionIndex* ix, const SessionIndexOpenIn* in, u32 count);

// Searches every indexed session (an open session's doc replaces its file's), newest first. False when cancelled.
bool session_index_search(const SessionIndex* ix, const SessionSearchOpts* opts, Vec<ChatMatch>* tmp,
                          SessionSearchResult* out);

void session_index_free(SessionIndex* ix);

// Pure: changes whenever anything search shows of an open session changes (`tr_gen`: SessStatus.tr_gen).
u64 session_open_key(const SessionHeader* h, const Transcript* tr, const StreamAccum* live, bool running, u32 tr_gen);

// One-shot search without a kept index: opts->projects on disk + opts->open_snaps (tests).
bool session_search_all(const SessionSearchOpts* opts, SessionSearchScratch* sc, SessionSearchResult* out);
