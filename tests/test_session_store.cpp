// Session JSONL store (project/session_store.h).
#include "zc/json.h"
#include "zc/str.h"
#include "llm/ids.h"
#include "project/paths.h"
#include "project/session_store.h"
#include "test.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void use_scratch(const char* name) {
    char dir[PATH_CAP];
    test_temp_path8(name, dir, sizeof(dir));
    paths_init(dir, nullptr, false);
}

static const char* NASTY = "quotes \" and \\ backslashes, newlines\nand\r\nCRLF, tabs\t, controls \x01\x02\x1f\x7f, "
                           "non-ASCII \xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x98\x80, json {\"a\":[1,2]}, end";

// A transcript with every part kind, flags, providers, usage and nasty strings. `big` = large base64 payload.
static void build(Transcript* t, const char* big) {
    u32 m = tr_add_msg(t, ROLE_USER, PROV_NONE, 3);
    tr_add_text(t, m, NASTY);
    Part* p = tr_add_part(t, m, PART_IMAGE);
    const u32 mt = tr_str(t, "image/png"), dt = tr_str(t, big), nm = tr_str(t, "shot \xC3\xA9.png");
    p = &t->parts.data[t->parts.count - 1];
    p->text = mt;
    p->data = dt;
    p->name = nm;
    const u32 pdf = tr_str(t, "application/pdf"), pd = tr_str(t, "JVBERi0xLjQK"), pn = tr_str(t, "spec.pdf");
    p = tr_add_part(t, m, PART_DOCUMENT);
    p->text = pdf;
    p->data = pd;
    p->name = pn;

    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_ANTHROPIC, 3, "claude-opus-5-5");
    const u32 th = tr_str(t, "Let me think\nabout \"this\""), sig = tr_str(t, "c2lnbmF0dXJl+/==");
    p = tr_add_part(t, m, PART_THINKING);
    p->text = th;
    p->opaque = sig;
    p->provider = PROV_ANTHROPIC;
    const u32 red = tr_str(t, "opaque-redacted-blob");
    p = tr_add_part(t, m, PART_THINKING);
    p->flags = PF_REDACTED;
    p->opaque = red;
    p->provider = PROV_ANTHROPIC;
    tr_add_tool_call(t, m, "toolu_01", "shell", "{\"command\":\"echo \\\"hi\\\"\\n\"}");
    const u32 sid = tr_str(t, "srv_1"), sn = tr_str(t, "web_search"), sa = tr_str(t, "{\"query\":\"x\"}");
    p = tr_add_part(t, m, PART_TOOL_CALL);
    p->flags = PF_SERVER_TOOL | PF_PARTIAL;
    p->id = sid;
    p->name = sn;
    p->args = sa;
    tr_add_notice(t, m, "switched provider \xE2\x86\x92 openai");
    Msg* mm = &t->msgs.data[m];
    mm->stop = STOP_TOOL_USE;
    mm->usage = { 1234, 567, 89000, 10, 300 };
    mm->time_ms = 1764850000123ull;

    m = tr_add_msg(t, ROLE_USER, PROV_NONE, 3);
    tr_add_tool_result(t, m, "toolu_01", NASTY, 0xFFFFFFFFu, true);
    const u32 gs = tr_str(t, "gemini-thought-sig");
    p = tr_add_part(t, m, PART_TOOL_RESULT);
    p->id = tr_str(t, "toolu_02");      // no pool add after taking p below this line
    p = &t->parts.data[t->parts.count - 1];
    p->opaque = gs;
    p->provider = PROV_GOOGLE;

    m = tr_add_msg(t, ROLE_ASSISTANT, PROV_OPENAI, 7, "gpt-6");
    tr_add_text(t, m, "");                // an empty text part survives as a part
    t->msgs.data[m].stop = STOP_END;
}

static bool same_str(const Transcript* a, u32 x, const Transcript* b, u32 y) { return !strcmp(tr_s(a, x), tr_s(b, y)); }

static bool same_transcript(const Transcript* a, const Transcript* b, u32 msgs) {
    if (a->msgs.count < msgs || b->msgs.count != msgs) return false;
    for (u32 i = 0; i < msgs; ++i) {
        const Msg* x = &a->msgs.data[i];
        const Msg* y = &b->msgs.data[i];
        if (x->role != y->role || x->provider != y->provider || x->stop != y->stop || x->account != y->account ||
            x->time_ms != y->time_ms || x->part_count != y->part_count || !same_str(a, x->model, b, y->model) ||
            memcmp(&x->usage, &y->usage, sizeof(Usage)))
            return false;
        for (u32 j = 0; j < x->part_count; ++j) {
            const Part* p = tr_part(a, i, j);
            const Part* q = tr_part(b, i, j);
            if (p->kind != q->kind || p->flags != q->flags || p->provider != q->provider || !same_str(a, p->text, b, q->text) ||
                !same_str(a, p->id, b, q->id) || !same_str(a, p->name, b, q->name) || !same_str(a, p->args, b, q->args) ||
                !same_str(a, p->opaque, b, q->opaque) || !same_str(a, p->data, b, q->data))
                return false;
        }
    }
    return true;
}

static char* make_base64(u32 n) {
    char* s = (char*)malloc(n + 1);
    const char* al = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (u32 i = 0; i < n; ++i) s[i] = al[(i * 7 + i / 64) % 64];
    s[n] = 0;
    return s;
}

TEST(test_session_json_roundtrip, "session: JSONL round trip of every part kind and nasty strings") {
    char* big = make_base64(3 * 1024 * 1024);
    Transcript t = {};
    build(&t, big);
    SessionHeader h = {};
    str_copy(h.id, sizeof(h.id), "20261204-120000-abcdef");
    str_copy(h.project, sizeof(h.project), "0123456789abcdef");
    str_copy(h.title, sizeof(h.title), NASTY);
    h.created_ms = 1764850000000ull;
    h.account = 3;
    str_copy(h.model, sizeof(h.model), "claude-opus-5-5");
    h.effort = EFF_HIGH;
    str_copy(h.mode, sizeof(h.mode), "auto-edit");
    h.flags = SESSION_PINNED | SESSION_ARCHIVED;
    Vec<char> text = {};
    session_write_header(&text, &h);
    for (u32 i = 0; i < t.msgs.count; ++i) session_write_msg(&text, &t, i);
    u32 lines = 0;
    for (u32 i = 0; i < text.count; ++i) lines += text.data[i] == '\n';
    CHECK(lines == 1 + t.msgs.count);               // nothing in the strings broke a line
    SessionHeader h2;
    Transcript back = {};
    CHECK(session_parse(text.data, text.count, &h2, &back));
    CHECK(!strcmp(h2.id, h.id) && !strcmp(h2.project, h.project) && !strcmp(h2.title, h.title));
    CHECK(h2.created_ms == h.created_ms && h2.account == 3 && !strcmp(h2.model, h.model) && h2.effort == EFF_HIGH);
    CHECK(!strcmp(h2.mode, "auto-edit") && h2.flags == (SESSION_PINNED | SESSION_ARCHIVED));
    CHECK(same_transcript(&t, &back, t.msgs.count));
    CHECK(strlen(tr_s(&back, tr_part(&back, 0, 1)->data)) == 3 * 1024 * 1024);
    tr_free(&back);

    // Unknown fields, unknown part kinds and malformed lines are ignored; a future header version still loads.
    const char* odd = "{\"v\":2,\"id\":\"x\",\"future\":{\"a\":[1]}}\r\n"
                      "{\"role\":\"assistant\",\"extra\":true,\"parts\":[{\"kind\":\"hologram\"},{\"kind\":\"text\",\"text\":\"ok\",\"new\":1}]}\r\n"
                      "{\"role\":\"robot\",\"parts\":[]}\n"
                      "{\"role\":\"user\",\"parts\":\"not an array\"}\n"
                      "not json at all\n"
                      "\n"
                      "{\"role\":\"user\",\"account\":-1,\"time\":\"soon\",\"usage\":{\"input\":1e9},\"parts\":[7,{\"kind\":\"text\",\"text\":12}]}\n";
    CHECK(session_parse(odd, strlen(odd), &h2, &back));
    CHECK(!strcmp(h2.id, "x") && h2.effort == EFF_DEFAULT && h2.flags == 0);
    CHECK(back.msgs.count == 2);
    CHECK(back.msgs.data[0].part_count == 1 && !strcmp(tr_s(&back, tr_part(&back, 0, 0)->text), "ok"));
    CHECK(back.msgs.data[1].account == 0 && back.msgs.data[1].time_ms == 0 && back.msgs.data[1].part_count == 1);
    tr_free(&back);
    const char* no_header = "garbage\n{\"role\":\"user\"}\n";
    CHECK(!session_parse(no_header, strlen(no_header), &h2, &back));
    CHECK(!session_parse("", 0, &h2, &back));
    tr_free(&back);
    tr_free(&t);
    vec_free(&text);
    free(big);
}

static void set_mtime(const char* project, const char* id, u64 unix_ms) {
    char path[PATH_CAP];
    session_path(project, id, path, sizeof(path));
    HANDLE f = CreateFileA(path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const u64 ft = unix_ms * 10000 + 116444736000000000ull;
    FILETIME t = { (DWORD)ft, (DWORD)(ft >> 32) };
    SetFileTime(f, nullptr, nullptr, &t);
    CloseHandle(f);
}

TEST(test_session_files, "session: create / append / torn line / rewind / rename / delete") {
    use_scratch("sessions");
    const char* project = "00000000000000aa";
    Transcript t = {};
    char* big = make_base64(200000);
    build(&t, big);
    SessionHeader h = {};
    str_copy(h.project, sizeof(h.project), project);
    str_copy(h.title, sizeof(h.title), "First");
    h.effort = EFF_DEFAULT;
    CHECK(session_create(&h));
    CHECK(path_id_ok(h.id) && h.created_ms > 0);
    CHECK(!session_create(&h));                     // same id: refused
    for (u32 i = 0; i < t.msgs.count; ++i) CHECK(session_append(&h, &t, i));
    CHECK(!session_append(&h, &t, 99));

    SessionHeader h2;
    Transcript back = {};
    CHECK(session_load(project, h.id, &h2, &back));
    CHECK(!strcmp(h2.title, "First") && h2.mtime_ms > 0 && !strcmp(h2.project, project));
    CHECK(same_transcript(&t, &back, t.msgs.count));

    // Torn last line (crash mid-append): ignored on load; the next append starts on a fresh line.
    char path[PATH_CAP];
    CHECK(session_path(project, h.id, path, sizeof(path)));
    HANDLE f = CreateFileA(path, FILE_APPEND_DATA, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(f != INVALID_HANDLE_VALUE);
    DWORD wrote = 0;
    const char torn[] = "{\"role\":\"assistant\",\"parts\":[{\"kind\":\"text\",\"text\":\"half a mess";
    WriteFile(f, torn, sizeof(torn) - 1, &wrote, nullptr);
    CloseHandle(f);
    CHECK(session_load(project, h.id, &h2, &back) && back.msgs.count == t.msgs.count);
    const u32 m = tr_add_msg(&t, ROLE_USER, PROV_NONE, 3);
    tr_add_text(&t, m, "after the crash");
    CHECK(session_append(&h, &t, m));
    CHECK(session_load(project, h.id, &h2, &back) && back.msgs.count == t.msgs.count);
    CHECK(same_transcript(&t, &back, t.msgs.count));

    // Rewind: keep the first two messages.
    CHECK(session_rewrite(&h, &t, 2));
    CHECK(session_load(project, h.id, &h2, &back) && back.msgs.count == 2 && same_transcript(&t, &back, 2));

    // Rename without loading the messages.
    CHECK(session_set_title(project, h.id, "Renamed \"title\"\n"));
    CHECK(session_load(project, h.id, &h2, &back) && !strcmp(h2.title, "Renamed \"title\"\n") && back.msgs.count == 2);
    CHECK(same_transcript(&t, &back, 2));
    CHECK(!session_set_title(project, "20000101-000000-000000", "missing"));
    // Pin / archive flags: header only, title and messages kept; the list sees them.
    CHECK(session_set_flags(project, h.id, SESSION_PINNED));
    CHECK(session_load(project, h.id, &h2, &back) && h2.flags == SESSION_PINNED && !strcmp(h2.title, "Renamed \"title\"\n") && back.msgs.count == 2);
    CHECK(session_set_flags(project, h.id, SESSION_ARCHIVED));
    Vec<SessionHeader> listed = {};
    CHECK(session_list(project, &listed) && listed.count == 1 && listed.data[0].flags == SESSION_ARCHIVED);
    vec_free(&listed);
    CHECK(session_set_flags(project, h.id, 0) && session_load(project, h.id, &h2, &back) && h2.flags == 0);

    // Move to another project: same id, header follows, flags / title / messages / file time kept.
    const char* other = "00000000000000bb";
    CHECK(session_set_flags(project, h.id, SESSION_PINNED));
    set_mtime(project, h.id, 1700000000000ull);
    CHECK(session_move(project, other, h.id));
    CHECK(!session_load(project, h.id, &h2, &back));
    CHECK(session_load(other, h.id, &h2, &back) && !strcmp(h2.project, other) && h2.flags == SESSION_PINNED && back.msgs.count == 2);
    CHECK(!strcmp(h2.title, "Renamed \"title\"\n") && same_transcript(&t, &back, 2) && h2.mtime_ms / 1000 == 1700000000ull);
    CHECK(!session_move(other, other, h.id));                       // same project
    CHECK(!session_move(project, other, h.id));                     // not there any more
    CHECK(!session_move(other, "bad/project", h.id) && session_load(other, h.id, &h2, &back));
    SessionHeader clash = {};
    str_copy(clash.project, sizeof(clash.project), project);
    str_copy(clash.id, sizeof(clash.id), h.id);
    CHECK(session_create(&clash));
    CHECK(!session_move(other, project, h.id));                     // the target has that id: both kept
    CHECK(session_load(other, h.id, &h2, &back) && back.msgs.count == 2);
    CHECK(session_delete(project, h.id) && session_move(other, project, h.id));
    CHECK(session_set_flags(project, h.id, 0));

    CHECK(!session_load(project, "..\\..\\x", &h2, &back));
    CHECK(!session_load("bad/project", h.id, &h2, &back));
    CHECK(session_delete(project, h.id) && !session_load(project, h.id, &h2, &back));
    tr_free(&back);
    tr_free(&t);
    free(big);
}


TEST(test_session_list, "session: list reads headers, newest first, skips junk") {
    use_scratch("session-list");
    const char* project = "00000000000000bb";
    const char* titles[3] = { "old", "newest", "middle" };
    const u64 times[3] = { 1700000000000ull, 1760000000000ull, 1730000000000ull };
    char ids[3][SESSION_ID_CAP];
    Transcript t = {};
    build(&t, "QUJD");
    for (u32 i = 0; i < 3; ++i) {
        SessionHeader h = {};
        str_copy(h.project, sizeof(h.project), project);
        str_copy(h.title, sizeof(h.title), titles[i]);
        h.account = i + 1;
        snprintf(h.id, sizeof(h.id), "s%u", i);
        CHECK(session_create(&h));
        for (u32 m = 0; m < t.msgs.count; ++m) session_append(&h, &t, m);
        str_copy(ids[i], SESSION_ID_CAP, h.id);
        set_mtime(project, h.id, times[i]);
    }
    // Junk in the folder: a file with a broken header, a non-jsonl file.
    char dir[PATH_CAP], junk[PATH_CAP];
    CHECK(paths_sessions_dir(project, dir, sizeof(dir)));
    path_join(junk, sizeof(junk), dir, "broken.jsonl");
    HANDLE f = CreateFileA(junk, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    DWORD wrote;
    WriteFile(f, "{\"v\":1,\"id\":", 12, &wrote, nullptr);
    CloseHandle(f);
    path_join(junk, sizeof(junk), dir, "notes.txt");
    f = CreateFileA(junk, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    CloseHandle(f);

    Vec<SessionHeader> list = {};
    CHECK(session_list(project, &list));
    CHECK(list.count == 3);
    if (list.count == 3) {
        CHECK(!strcmp(list.data[0].title, "newest") && !strcmp(list.data[1].title, "middle") && !strcmp(list.data[2].title, "old"));
        CHECK(list.data[0].mtime_ms == times[1] && list.data[0].account == 2 && !strcmp(list.data[0].id, ids[1]));
    }
    // Pin / archive: the list sees the flags right away, the other header fields stay, and the file time (the
    // activity order) is kept.
    CHECK(session_set_flags(project, ids[0], SESSION_PINNED));
    CHECK(session_list(project, &list) && list.count == 3);
    if (list.count == 3) {
        const SessionHeader* o = &list.data[2];
        CHECK(!strcmp(o->title, "old") && o->flags == SESSION_PINNED && o->mtime_ms == times[0] && o->account == 1);
        CHECK(list.data[0].flags == 0 && list.data[1].flags == 0);
    }
    CHECK(session_set_flags(project, ids[0], SESSION_ARCHIVED));
    CHECK(session_list(project, &list) && list.count == 3 && list.data[2].flags == SESSION_ARCHIVED && list.data[2].mtime_ms == times[0]);
    CHECK(session_set_flags(project, ids[0], 0));
    CHECK(session_list(project, &list) && list.count == 3 && list.data[2].flags == 0 && !strcmp(list.data[2].title, "old"));
    // The Chats pseudo-project ("chats") works the same.
    SessionHeader c = {};
    str_copy(c.project, sizeof(c.project), "chats");
    str_copy(c.title, sizeof(c.title), "a chat");
    CHECK(session_create(&c) && session_set_flags("chats", c.id, SESSION_PINNED | SESSION_ARCHIVED));
    CHECK(session_list("chats", &list) && list.count == 1 && list.data[0].flags == (SESSION_PINNED | SESSION_ARCHIVED));
    CHECK(session_list("00000000000000cc", &list) && list.count == 0);      // empty project
    CHECK(!session_list("..", &list));
    char id[SESSION_ID_CAP], id2[SESSION_ID_CAP];
    session_new_id(id);
    session_new_id(id2);
    CHECK(path_id_ok(id) && strlen(id) == 22 && strcmp(id, id2) != 0);
    vec_free(&list);
    tr_free(&t);
}
