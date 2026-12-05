// Project-less chats (project/chats.h): reserved id, scratch paths, the delete guard (never outside
// <data dir>\chats\), guarded delete with links, session store listing for "chats", turn context + prompt.
#include "agent/session.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include "project/chats.h"
#include "project/paths.h"
#include "project/projects.h"
#include "project/prompt.h"
#include "project/session_store.h"
#include "test.h"
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <string.h>

static void put(const char* dir, const char* name, const char* text) {
    char path[PATH_CAP];
    CHECK(path_join(path, sizeof(path), dir, name));
    CHECK(file_write_atomic(path, text, (u32)strlen(text)));
}

TEST(test_chats_ids, "chats: reserved id, never a project id") {
    CHECK(chats_is("chats"));
    CHECK(chats_is(CHATS_ID));
    CHECK(!chats_is(nullptr) && !chats_is("") && !chats_is("Chats") && !chats_is("chats2"));
    CHECK(path_id_ok(CHATS_ID));
    char id[PROJECT_ID_LEN];
    project_id_for_path("C:\\work\\chats", id);         // folder ids are 16 hex digits: can't collide
    CHECK(strlen(id) == 16 && !chats_is(id));
    // A projects.ini row claiming the id is still just a row; ProjectTable never synthesizes "chats".
    ProjectTable t = {};
    projects_parse(&t, "", 0);
    CHECK(projects_find(&t, CHATS_ID) == nullptr);
    projects_free(&t);
}

TEST(test_chats_paths, "chats: scratch path construction") {
    char out[PATH_CAP];
    CHECK(chats_scratch_path("D:\\data\\chats", "20261204-153012-a1b2c3", out, sizeof(out)));
    CHECK(!strcmp(out, "D:\\data\\chats\\20261204-153012-a1b2c3"));
    CHECK(!chats_scratch_path("D:\\data\\chats", "..", out, sizeof(out)) && !out[0]);
    CHECK(!chats_scratch_path("D:\\data\\chats", "a\\b", out, sizeof(out)));
    CHECK(!chats_scratch_path("D:\\data\\chats", "a/b", out, sizeof(out)));
    CHECK(!chats_scratch_path("D:\\data\\chats", "", out, sizeof(out)));
    CHECK(!chats_scratch_path("D:\\data\\chats", nullptr, out, sizeof(out)));
    CHECK(!chats_scratch_path("", "abc", out, sizeof(out)));
    char small[16];
    CHECK(!chats_scratch_path("D:\\data\\chats", "20261204-153012-a1b2c3", small, sizeof(small)) && !small[0]);

    char data[PATH_CAP], dir[PATH_CAP], expect[PATH_CAP];
    test_temp_path8("chats-paths", data, sizeof(data));
    paths_init(data, nullptr, true);
    CHECK(paths_chats_dir(dir, sizeof(dir)));
    snprintf(expect, sizeof(expect), "%s\\chats", data);
    CHECK(!strcmp(dir, expect));
    CHECK(chats_scratch_dir("s1", false, out, sizeof(out)) && !path_is_dir(out));      // not created until asked
    CHECK(chats_scratch_dir("s1", true, out, sizeof(out)) && path_is_dir(out));
    snprintf(expect, sizeof(expect), "%s\\chats\\s1", data);
    CHECK(!strcmp(out, expect));
    CHECK(!chats_scratch_dir("..\\x", true, out, sizeof(out)));
}

TEST(test_chats_guard, "chats: delete-path guard") {
    const char* base = "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chats";
    CHECK(chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chats\\20261204-153012-a1b2c3"));
    CHECK(chats_scratch_path_ok(base, "c:\\users\\U\\appdata\\local\\multi-acc-ade\\CHATS\\abc"));      // case-insensitive
    CHECK(chats_scratch_path_ok("\\\\srv\\share\\chats", "\\\\srv\\share\\chats\\abc"));
    CHECK(!chats_scratch_path_ok(base, base));                                          // the parent itself
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chats\\"));
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade"));
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chats\\a\\b"));     // deeper
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chats\\.."));
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chats\\..\\sessions"));
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chats/abc"));
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\chatsX\\abc"));    // sibling prefix
    CHECK(!chats_scratch_path_ok(base, "C:\\Users\\u\\AppData\\Local\\multi-acc-ade\\sessions\\abc"));
    CHECK(!chats_scratch_path_ok(base, "D:\\abc"));
    CHECK(!chats_scratch_path_ok(base, ""));
    CHECK(!chats_scratch_path_ok(base, nullptr));
    // The base itself must be an absolute folder named "chats".
    CHECK(!chats_scratch_path_ok("C:\\Users\\u", "C:\\Users\\u\\abc"));
    CHECK(!chats_scratch_path_ok("chats", "chats\\abc"));
    CHECK(!chats_scratch_path_ok("C:\\", "C:\\abc"));
    CHECK(!chats_scratch_path_ok("C:\\a\\..\\chats", "C:\\a\\..\\chats\\abc"));
    CHECK(!chats_scratch_path_ok("\\\\?\\C:\\chats", "\\\\?\\C:\\chats\\abc"));
    CHECK(!chats_scratch_path_ok("", "\\abc"));
    CHECK(!chats_scratch_path_ok(nullptr, "C:\\chats\\abc"));
}

// A directory junction `link` → `target` (no admin rights needed for junctions).
static bool make_junction(const char* link8, const char* target8) {
    wchar_t link[PATH_CAP], target[PATH_CAP];
    if (!wide_from_utf8_trunc(link, PATH_CAP, link8) || !wide_from_utf8_trunc(target, PATH_CAP, target8) || !CreateDirectoryW(link, nullptr)) return false;
    wchar_t subst[PATH_CAP + 8];
    swprintf(subst, PATH_CAP + 8, L"\\??\\%s", target);
    const u32 sn = (u32)wcslen(subst) * 2, pn = (u32)wcslen(target) * 2;
    struct {
        DWORD tag;
        WORD data_len, reserved;
        WORD subst_off, subst_len, print_off, print_len;
        wchar_t buf[PATH_CAP * 2 + 16];
    } rp = {};
    rp.tag = IO_REPARSE_TAG_MOUNT_POINT;
    rp.subst_off = 0;
    rp.subst_len = (WORD)sn;
    rp.print_off = (WORD)(sn + 2);
    rp.print_len = (WORD)pn;
    memcpy(rp.buf, subst, sn + 2);
    memcpy((char*)rp.buf + sn + 2, target, pn + 2);
    rp.data_len = (WORD)(8 + sn + 2 + pn + 2);
    HANDLE h = CreateFileW(link, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, &rp, 8 + rp.data_len, nullptr, 0, &got, nullptr);
    CloseHandle(h);
    return ok != 0;
}

TEST(test_chats_delete, "chats: scratch delete stays inside the chat folder") {
    char data[PATH_CAP], outside[PATH_CAP], dir[PATH_CAP], other[PATH_CAP], path[PATH_CAP];
    test_temp_path8("chats-delete", data, sizeof(data));
    test_temp_path8("chats-delete-outside", outside, sizeof(outside));
    CHECK(dir_create_all(outside));
    put(outside, "keep.txt", "must survive");
    paths_init(data, nullptr, true);

    CHECK(chats_scratch_dir("victim", true, dir, sizeof(dir)));
    CHECK(chats_scratch_dir("neighbour", true, other, sizeof(other)));
    put(other, "n.txt", "neighbour stays");
    put(dir, "README.md", "# notes\n");
    put(dir, "sub\\deep\\x.txt", "x");
    CHECK(path_join(path, sizeof(path), dir, "sub\\ro.txt"));
    CHECK(file_write_atomic(path, "ro", 2));
    wchar_t w[PATH_CAP];
    wide_from_utf8_trunc(w, PATH_CAP, path);
    SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY);
    char link[PATH_CAP];
    CHECK(path_join(link, sizeof(link), dir, "link-out"));
    const bool junction = make_junction(link, outside);
    CHECKF(junction, "junction not created (error %lu)", GetLastError());

    CHECK(chats_scratch_delete("victim"));
    CHECK(!path_is_dir(dir));
    char keep[PATH_CAP];
    CHECK(path_join(keep, sizeof(keep), outside, "keep.txt"));
    CHECK(path_is_file(keep));                          // the junction was unlinked, not followed
    CHECK(path_join(path, sizeof(path), other, "n.txt") && path_is_file(path));
    char chats[PATH_CAP];
    CHECK(paths_chats_dir(chats, sizeof(chats)) && path_is_dir(chats));

    CHECK(chats_scratch_delete("never-created"));      // nothing to do
    CHECK(!chats_scratch_delete(".."));
    CHECK(!chats_scratch_delete("a\\..\\..\\"));
    CHECK(!chats_scratch_delete(""));
    CHECK(path_is_dir(chats) && path_is_dir(other) && path_is_file(keep));

    // The scratch folder itself being a junction: only the link goes.
    char self[PATH_CAP];
    CHECK(path_join(self, sizeof(self), chats, "linked"));
    if (make_junction(self, outside)) {
        CHECK(chats_scratch_delete("linked"));
        CHECK(!path_is_dir(self) && path_is_file(keep));
    }
    // A file where the folder should be isn't touched.
    put(chats, "afile", "not a folder");
    CHECK(!chats_scratch_delete("afile"));
    CHECK(path_join(path, sizeof(path), chats, "afile") && path_is_file(path));
}

TEST(test_chats_sessions, "chats: session store under sessions\\chats") {
    char data[PATH_CAP];
    test_temp_path8("chats-sessions", data, sizeof(data));
    paths_init(data, nullptr, true);
    SessionHeader a = {}, b = {};
    str_copy(a.project, sizeof(a.project), CHATS_ID);
    str_copy(a.title, sizeof(a.title), "First chat");
    str_copy(a.id, sizeof(a.id), "20261204-100000-aaaaaa");
    CHECK(session_create(&a));
    str_copy(b.project, sizeof(b.project), CHATS_ID);
    str_copy(b.id, sizeof(b.id), "20261204-110000-bbbbbb");
    CHECK(session_create(&b));
    // b is newer: bump its file time.
    char pb[PATH_CAP], expect[PATH_CAP];
    CHECK(session_path(CHATS_ID, b.id, pb, sizeof(pb)));
    snprintf(expect, sizeof(expect), "%s\\sessions\\chats\\%s.jsonl", data, b.id);
    CHECK(!strcmp(pb, expect));
    wchar_t w[PATH_CAP];
    wide_from_utf8_trunc(w, PATH_CAP, pb);
    HANDLE h = CreateFileW(w, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        ULARGE_INTEGER u = { { ft.dwLowDateTime, ft.dwHighDateTime } };
        u.QuadPart += 600ull * 10000000ull;
        ft.dwLowDateTime = u.LowPart;
        ft.dwHighDateTime = u.HighPart;
        SetFileTime(h, nullptr, nullptr, &ft);
        CloseHandle(h);
    }
    Vec<SessionHeader> list = {};
    CHECK(session_list(CHATS_ID, &list));
    CHECKF(list.count == 2, "got %u", list.count);
    if (list.count == 2) {
        CHECK(!strcmp(list.data[0].id, b.id) && !strcmp(list.data[1].id, a.id));
        CHECK(!strcmp(list.data[1].title, "First chat") && !strcmp(list.data[0].project, CHATS_ID));
    }
    CHECK(session_set_title(CHATS_ID, a.id, "Renamed"));
    CHECK(session_delete(CHATS_ID, b.id));
    CHECK(session_list(CHATS_ID, &list) && list.count == 1 && !strcmp(list.data[0].title, "Renamed"));
    vec_free(&list);
}

TEST(test_chats_turn_context, "chats: turn context + prompt (line, no instruction files)") {
    char data[PATH_CAP], dir[PATH_CAP];
    test_temp_path8("chats-turn", data, sizeof(data));
    paths_init(data, nullptr, true);
    CHECK(chats_scratch_dir("20261204-120000-cccccc", true, dir, sizeof(dir)));
    put(dir, "AGENTS.md", "SECRET-AGENTS-RULE\n");
    put(dir, "CLAUDE.md", "SECRET-CLAUDE-RULE\n");

    TurnContext ctx = {};
    const char* extra[] = { "C:\\elsewhere" };
    ctx.root = "C:\\project";
    ctx.extra_roots = extra;
    ctx.extra_root_count = 1;
    ctx.project_instructions = "project text";
    ctx.read_agents_md = ctx.read_claude_md = ctx.read_gemini_md = true;
    ctx.global_instructions = "Global rule.";
    char line[1536];
    chats_turn_context(&ctx, dir, line, sizeof(line));
    CHECK(ctx.root == dir && !strcmp(ctx.root, dir));
    CHECK(ctx.extra_root_count == 0);
    CHECK(!ctx.read_agents_md && !ctx.read_claude_md && !ctx.read_gemini_md);
    CHECK(ctx.project_instructions == line);
    const char* expect =
        "This conversation isn't tied to a project. Your working folder is a private scratch folder for this chat; "
        "ask the user for paths if they want you to work on their files.";
    CHECKF(!strcmp(line, expect), "got: %s", line);
    CHECK(!strcmp(ctx.global_instructions, "Global rule."));       // untouched

    // The prompt the loop would build from it (agent/loop_prompt.cpp maps TurnContext → PromptInputs like this).
    const char* roots[] = { ctx.root };
    PromptInputs in = {};
    in.roots = roots;
    in.root_count = 1;
    in.shell_desc = "Git Bash (C:/Program Files/Git/bin/bash.exe)";
    in.global_instructions = ctx.global_instructions;
    in.project_instructions = ctx.project_instructions;
    in.read_agents_md = ctx.read_agents_md;
    in.read_claude_md = ctx.read_claude_md;
    in.read_gemini_md = ctx.read_gemini_md;
    in.model_desc = "Test Model (fake)";
    in.is_scratch_chat = true;
    Vec<char> cached = {}, rest = {}, dynamic = {};
    CHECK(prompt_build(&in, &cached, &rest, &dynamic));
    const char* r = rest.data ? rest.data : "";
    CHECKF(strstr(r, line) != nullptr, "rest:\n%s", r);
    CHECK(strstr(r, "Global rule.") != nullptr);
    CHECK(!strstr(r, "SECRET-AGENTS-RULE") && !strstr(r, "SECRET-CLAUDE-RULE"));
    CHECK(!cached.data || !strstr(cached.data, "SECRET-AGENTS-RULE"));
    CHECK(cached.data && !strstr(cached.data, "C:/project") && !strstr(cached.data, "C:\\project") && !strstr(cached.data, "elsewhere"));
    // Per-chat scratch id stays out of cached and rest (prompt caching) and appears in dynamic.
    CHECK(!strstr(cached.data, "20261204-120000-cccccc") && !strstr(r, "20261204-120000-cccccc"));
    CHECK(dynamic.data && strstr(dynamic.data, "20261204-120000-cccccc") != nullptr);
    vec_free(&cached);
    vec_free(&rest);
    vec_free(&dynamic);
}
