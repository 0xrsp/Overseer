// Projects table and projects.ini (project/projects.h).
#include "core/str.h"
#include "llm/ids.h"
#include "project/paths.h"
#include "project/projects.h"
#include "test.h"
#include <stdlib.h>
#include <string.h>

TEST(test_project_paths, "projects: path normalization and ids") {
    char a[512], b[512];
    CHECK(project_normalize_path("c:/Work/Repo/", a, sizeof(a)) && !strcmp(a, "C:\\Work\\Repo"));
    CHECK(project_normalize_path("C:\\Work\\.\\x\\..\\Repo\\\\", b, sizeof(b)) && !strcmp(b, "C:\\Work\\Repo"));
    CHECK(project_normalize_path("c:\\", a, sizeof(a)) && !strcmp(a, "C:\\"));
    CHECK(!project_normalize_path("", a, sizeof(a)) && !project_normalize_path(nullptr, a, sizeof(a)));
    char small[6];
    CHECK(!project_normalize_path("C:\\Work\\Repo", small, sizeof(small)));
    char id1[PROJECT_ID_LEN], id2[PROJECT_ID_LEN], id3[PROJECT_ID_LEN];
    project_id_for_path("C:\\Work\\Repo", id1);
    project_id_for_path("c:\\work\\REPO", id2);
    project_id_for_path("C:\\Work\\Repo2", id3);
    CHECK(strlen(id1) == 16 && !strcmp(id1, id2) && strcmp(id1, id3) && path_id_ok(id1));
    // Non-ASCII folder names fold case too.
    project_id_for_path("C:\\\xC3\x89t\xC3\xA9", id1);         // "Été"
    project_id_for_path("C:\\\xC3\xA9T\xC3\x89", id2);         // "éTÉ"
    CHECK(!strcmp(id1, id2));
}

TEST(test_projects_table, "projects: add / find_by_path / remove / round trip") {
    char dir[PATH_CAP];
    test_temp_path8("projects", dir, sizeof(dir));
    paths_init(dir, nullptr, false);
    ProjectTable t = {};
    CHECK(!projects_load(&t) && t.rows.count == 0);
    Project* p = projects_add(&t, "C:\\Work\\Repo", "");
    CHECK(p && !strcmp(p->name, "Repo") && p->root_count == 1 && p->default_effort == EFF_DEFAULT && p->created_ms);
    char id[PROJECT_ID_LEN];
    str_copy(id, sizeof(id), p->id);
    CHECK(project_add_root(p, "D:\\shared\\lib"));
    CHECK(project_add_root(p, "d:/SHARED/lib/"));   // duplicate: ignored
    CHECK(p->root_count == 2);
    p->default_account = 4;
    str_copy(p->default_model, sizeof(p->default_model), "gpt-6");
    p->default_effort = EFF_LOW;
    str_copy(p->default_mode, sizeof(p->default_mode), "plan");
    str_copy(p->instructions_file, sizeof(p->instructions_file), "docs\\AGENT NOTES.md");
    str_copy(p->instructions, sizeof(p->instructions), "Line 1\r\nLine \"2\"\n\tindented; # not a comment\n  ");
    p->flags = PRJ_ADE_DIR | PRJ_NO_GEMINI_MD;
    CHECK(projects_add(&t, "c:/work/repo", "other name") == p);       // same folder: same project
    Project* q = projects_add(&t, "C:\\Work\\Repo\\sub", "Nested");
    CHECK(q && strcmp(q->id, id) && t.rows.count == 2);
    p = projects_find(&t, id);

    CHECK(projects_find_by_path(&t, "C:\\Work\\Repo") == p);
    CHECK(projects_find_by_path(&t, "c:\\work\\repo\\src\\main.cpp") == p);
    CHECK(projects_find_by_path(&t, "C:\\Work\\Repo\\sub\\x") == projects_find(&t, q->id));   // longest root wins
    CHECK(projects_find_by_path(&t, "C:\\Work\\Repository") == nullptr);                      // not a prefix match
    CHECK(projects_find_by_path(&t, "D:\\Shared\\Lib\\a.h") == p);
    CHECK(projects_find_by_path(&t, "E:\\") == nullptr);

    CHECK(projects_save(&t));
    ProjectTable back = {};
    CHECK(projects_load(&back) && back.rows.count == 2);
    const Project* b = projects_find(&back, id);
    CHECK(b && !strcmp(b->name, "Repo") && b->root_count == 2 && !strcmp(b->roots[0], "C:\\Work\\Repo") && !strcmp(b->roots[1], "D:\\shared\\lib"));
    CHECK(b && b->default_account == 4 && !strcmp(b->default_model, "gpt-6") && b->default_effort == EFF_LOW && !strcmp(b->default_mode, "plan"));
    CHECK(b && !strcmp(b->instructions_file, p->instructions_file) && !strcmp(b->instructions, p->instructions));
    CHECK(b && b->flags == (PRJ_ADE_DIR | PRJ_NO_GEMINI_MD) && b->created_ms == p->created_ms);

    CHECK(projects_remove(&back, id) && !projects_find(&back, id) && back.rows.count == 1 && !projects_remove(&back, id));
    CHECK(projects_save(&back) && projects_load(&t) && t.rows.count == 1);
    projects_free(&t);
    projects_free(&back);
}

TEST(test_projects_parse_bad, "projects: malformed rows dropped") {
    const char* text = "[Project]\nId=0000000000000001\nName=ok\nRoot=C:\\a\n"
                       "[Project]\nId=0000000000000001\nName=dup\nRoot=C:\\b\n"
                       "[Project]\nId=..\\evil\nRoot=C:\\c\n"
                       "[Project]\nId=0000000000000002\nName=no roots\n"
                       "[Project]\nName=id from root\nRoot=C:\\d\nEffort=bogus\nAccount=-3\n";
    ProjectTable t = {};
    projects_parse(&t, text, strlen(text));
    CHECK(t.rows.count == 2);
    CHECK(projects_find(&t, "0000000000000001") && !strcmp(projects_find(&t, "0000000000000001")->name, "ok"));
    char id[PROJECT_ID_LEN];
    project_id_for_path("C:\\d", id);
    const Project* d = projects_find(&t, id);
    CHECK(d && d->default_effort == EFF_DEFAULT && d->default_account == 0);
    projects_free(&t);
}
