// Search all chats index: unsearched-text stripping, cached docs, refresh invalidation, open-session docs.
#include "test.h"
#include "project/chats.h"
#include "project/paths.h"
#include "project/session_index.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include <string.h>

namespace {

bool pool_has(const Transcript* t, const char* needle) {
    const u32 n = (u32)strlen(needle);
    for (u32 i = 0; i + n <= t->pool.size; ++i)
        if (!memcmp(t->pool.data + i, needle, n)) return true;
    return false;
}

void add_session(const char* project, const char* id, const char* title, const char* text, u64 mtime_ms) {
    SessionHeader h = {};
    str_copy(h.id, sizeof(h.id), id);
    str_copy(h.project, sizeof(h.project), project);
    str_copy(h.title, sizeof(h.title), title);
    h.created_ms = 1000;
    CHECK(session_create(&h));
    Transcript t = {};
    const u32 m = tr_add_msg(&t, ROLE_USER);
    tr_add_text(&t, m, text);
    CHECK(session_append(&h, &t, m));
    tr_free(&t);
    char path[PATH_CAP];
    CHECK(session_path(project, id, path, sizeof(path)));
    file_set_mtime_ms(path, mtime_ms);
}

void append_text(const char* project, const char* id, const char* text) {
    SessionHeader h = {};
    str_copy(h.id, sizeof(h.id), id);
    str_copy(h.project, sizeof(h.project), project);
    Transcript t = {};
    const u32 m = tr_add_msg(&t, ROLE_ASSISTANT);
    tr_add_text(&t, m, text);
    CHECK(session_append(&h, &t, m));
    tr_free(&t);
}

u32 search_groups(const SessionIndex* ix, const char* q, bool archived, SessionSearchResult* res) {
    SessionSearchOpts o = {};
    o.query = q;
    o.query_len = (u32)strlen(q);
    o.include_archived = archived;
    Vec<ChatMatch> tmp = {};
    CHECK(session_index_search(ix, &o, &tmp, res));
    vec_free(&tmp);
    return res->groups.count;
}

}  // namespace

TEST(test_session_search_strip_unsearched, "session_search: tool output and thinking text are dropped while parsing, the rest kept") {
    Transcript src = {};
    const u32 m0 = tr_add_msg(&src, ROLE_ASSISTANT, PROV_ANTHROPIC, 1, "claude-opus-5-5");
    {
        const u32 th = tr_str(&src, "REASONING_NEEDLE inner thoughts");
        Part* tp = tr_add_part(&src, m0, PART_THINKING);
        tp->text = th;
    }
    tr_add_tool_call(&src, m0, "c1", "Bash", "{\"command\":\"type log.txt\"}");
    // Big tool output with JSON-looking text and escaped quotes that must not confuse the scanner.
    Vec<char> out = {};
    const char* chunk = "OUTPUT_NEEDLE \"kind\": \"text\", \"text\": \"x\" {\\} ";
    for (u32 i = 0; i < 300; ++i) vec_append(&out, chunk, (u32)strlen(chunk));
    vec_push(&out, '\0');
    tr_add_tool_result(&src, m0, "c1", out.data, out.count - 1, false);
    vec_free(&out);
    tr_add_text(&src, m0, "The answer mentions KEPT_NEEDLE \"quoted\" \\ here.");

    SessionHeader hdr = {};
    str_copy(hdr.id, sizeof(hdr.id), "20261208-100000-aa11bb");
    str_copy(hdr.project, sizeof(hdr.project), CHATS_ID);
    Vec<char> jsonl = {};
    session_write_header(&jsonl, &hdr);
    session_write_msg(&jsonl, &src, 0);
    CHECK(jsonl.count > 10000);
    tr_free(&src);

    SessionSearchScratch sc = {};
    SessionHeader ph = {};
    CHECK(session_parse_search_jsonl(jsonl.data, jsonl.count, &ph, &sc.tr, &sc));
    CHECK(sc.tr.msgs.count == 1);
    CHECK(sc.tr.parts.count == 4);
    CHECK(!pool_has(&sc.tr, "OUTPUT_NEEDLE"));
    CHECK(!pool_has(&sc.tr, "REASONING_NEEDLE"));
    CHECK(pool_has(&sc.tr, "KEPT_NEEDLE \"quoted\" \\ here."));
    CHECK(pool_has(&sc.tr, "type log.txt"));
    if (sc.tr.parts.count == 4) {
        CHECK(sc.tr.parts.data[2].kind == PART_TOOL_RESULT);
        CHECK(!strcmp(tr_s(&sc.tr, sc.tr.parts.data[2].id), "c1"));
    }

    SessionSearchResult res = {};
    session_search_transcript(&ph, "Chats", &sc.tr, nullptr, false, "KEPT_NEEDLE", 11, false, false, &sc, &res);
    CHECK(res.groups.count == 1);
    session_search_transcript(&ph, "Chats", &sc.tr, nullptr, false, "log.txt", 7, false, false, &sc, &res);
    CHECK(res.groups.count == 2);   // the tool row's argument summary
    session_search_result_free(&res);
    session_search_scratch_free(&sc);
    vec_free(&jsonl);
}

TEST(test_session_index_refresh, "session_index: docs are cached and rebuilt only for new / changed / removed files") {
    char dir[PATH_CAP];
    test_temp_path8("sess_index", dir, sizeof(dir));
    paths_init(dir, nullptr, true);
    add_session(CHATS_ID, "20261208-100000-000001", "First", "alpha_needle in chat one", 1700000001000ull);
    add_session("p1", "20261208-100000-000002", "Second", "alpha_needle in chat two", 1700000002000ull);
    add_session("p1", "20261208-100000-000003", "Third", "beta_needle only", 1700000003000ull);

    SessionProjectDesc projs[2] = {};
    str_copy(projs[0].id, sizeof(projs[0].id), CHATS_ID);
    str_copy(projs[0].name, sizeof(projs[0].name), CHATS_NAME);
    str_copy(projs[1].id, sizeof(projs[1].id), "p1");
    str_copy(projs[1].name, sizeof(projs[1].name), "Engine");

    SessionIndex ix = {};
    SessionSearchResult res = {};
    session_index_refresh(&ix, projs, 2);
    CHECK(ix.rebuilt == 3);
    CHECK(search_groups(&ix, "alpha_needle", true, &res) == 2);
    if (res.groups.count == 2) {
        CHECK(!strcmp(res.groups.data[0].header.id, "20261208-100000-000002"));     // newest first
        CHECK(!strcmp(res.groups.data[0].project_name, "Engine"));
    }

    // Nothing changed: nothing rebuilt.
    session_index_refresh(&ix, projs, 2);
    CHECK(ix.rebuilt == 0);

    // An appended message rebuilds just that session.
    append_text("p1", "20261208-100000-000003", "now alpha_needle too");
    session_index_refresh(&ix, projs, 2);
    CHECK(ix.rebuilt == 1);
    CHECK(search_groups(&ix, "alpha_needle", true, &res) == 3);

    // Archiving keeps the file time and size, but the listed header is picked up.
    CHECK(session_set_flags(CHATS_ID, "20261208-100000-000001", SESSION_ARCHIVED));
    session_index_refresh(&ix, projs, 2);
    CHECK(search_groups(&ix, "alpha_needle", false, &res) == 2);
    CHECK(search_groups(&ix, "alpha_needle", true, &res) == 3);

    // Renames are found through the title.
    CHECK(session_set_title("p1", "20261208-100000-000002", "Renamed gamma_title"));
    session_index_refresh(&ix, projs, 2);
    CHECK(search_groups(&ix, "gamma_title", true, &res) == 1);
    if (res.groups.count == 1) CHECK(res.groups.data[0].title_matched);

    // A deleted session drops out; a project no longer listed drops its sessions.
    CHECK(session_delete("p1", "20261208-100000-000003"));
    session_index_refresh(&ix, projs, 2);
    CHECK(ix.entries.count == 2);
    CHECK(search_groups(&ix, "beta_needle", true, &res) == 0);
    session_index_refresh(&ix, projs, 1);
    CHECK(ix.entries.count == 1);
    CHECK(search_groups(&ix, "alpha_needle", true, &res) == 1);

    session_search_result_free(&res);
    session_index_free(&ix);
}

TEST(test_session_index_open, "session_index: open-session docs replace their file, are reused by key, and dropped when closed") {
    char dir[PATH_CAP];
    test_temp_path8("sess_index_open", dir, sizeof(dir));
    paths_init(dir, nullptr, true);
    add_session(CHATS_ID, "20261208-110000-000001", "On disk", "disk_needle text", 1700000001000ull);

    SessionProjectDesc proj = {};
    str_copy(proj.id, sizeof(proj.id), CHATS_ID);
    str_copy(proj.name, sizeof(proj.name), CHATS_NAME);
    SessionIndex ix = {};
    session_index_refresh(&ix, &proj, 1);

    // The open copy has an extra message that isn't saved yet.
    SessionHeader h = {};
    str_copy(h.id, sizeof(h.id), "20261208-110000-000001");
    str_copy(h.project, sizeof(h.project), CHATS_ID);
    str_copy(h.title, sizeof(h.title), "On disk");
    Transcript tr = {};
    tr_add_text(&tr, tr_add_msg(&tr, ROLE_USER), "disk_needle text");
    tr_add_text(&tr, tr_add_msg(&tr, ROLE_ASSISTANT), "open_needle reply");
    const u64 key = session_open_key(&h, &tr, nullptr, false, 0);
    SessionOpenSnap snap;
    session_open_snap_capture(&snap, &h, &tr, nullptr, false);

    SessionIndexOpenIn in = {};
    str_copy(in.project, sizeof(in.project), CHATS_ID);
    str_copy(in.id, sizeof(in.id), h.id);
    in.key = key;
    in.snap = &snap;
    session_index_set_open(&ix, &in, 1);
    session_open_snap_free(&snap);

    SessionSearchResult res = {};
    CHECK(search_groups(&ix, "open_needle", true, &res) == 1);
    CHECK(res.sessions_scanned == 1);   // not counted twice (file + open copy)

    // Same key, no snapshot: the cached doc is kept.
    in.snap = nullptr;
    session_index_set_open(&ix, &in, 1);
    CHECK(ix.open.count == 1);
    CHECK(search_groups(&ix, "open_needle", true, &res) == 1);

    // The content key follows changes.
    tr_add_text(&tr, tr_add_msg(&tr, ROLE_USER), "more");
    CHECK(session_open_key(&h, &tr, nullptr, false, 0) != key);
    CHECK(session_open_key(&h, &tr, nullptr, true, 0) != session_open_key(&h, &tr, nullptr, false, 0));
    CHECK(session_open_key(&h, &tr, nullptr, false, 1) != session_open_key(&h, &tr, nullptr, false, 0));

    // A key the index doesn't have and no snapshot: dropped, the file is searched instead.
    in.key = key + 1;
    session_index_set_open(&ix, &in, 1);
    CHECK(ix.open.count == 0);
    CHECK(search_groups(&ix, "open_needle", true, &res) == 0);
    CHECK(search_groups(&ix, "disk_needle", true, &res) == 1);

    tr_free(&tr);
    session_search_result_free(&res);
    session_index_free(&ix);
}
