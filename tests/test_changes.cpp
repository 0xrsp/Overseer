// Changes panel diff rows (app/changes_panel_rows). The GUI isn't linked into the tests, so the pure file is compiled
// here.
#include "app/changes_panel_rows.cpp"
#include "test.h"
#include <string.h>

static const char A[] = "one\ntwo\nthree\nfour\nfive\n";
static const char B[] = "one\nTWO\nthree\nfour\nfive\nsix\n";

TEST(test_changes_counts, "changes: line counts") {
    u32 add = 9, del = 9;
    CHECK(diff_count_texts(A, (u32)strlen(A), B, (u32)strlen(B), &add, &del));
    CHECKF(add == 2 && del == 1, "+%u -%u", add, del);
    CHECK(diff_count_texts(nullptr, 0, B, (u32)strlen(B), &add, &del));     // new file
    CHECKF(add == 6 && del == 0, "+%u -%u", add, del);
    CHECK(diff_count_texts(A, (u32)strlen(A), "", 0, &add, &del));          // deleted file
    CHECKF(add == 0 && del == 5, "+%u -%u", add, del);
    CHECK(diff_count_texts(A, (u32)strlen(A), A, (u32)strlen(A), &add, &del));
    CHECK(add == 0 && del == 0);
}

TEST(test_changes_rows, "changes: unified and split rows") {
    DiffResult r = {};
    CHECK(diff_lines(&r, A, (u32)strlen(A), B, (u32)strlen(B), 1));
    Vec<DiffRow> rows = {};
    CHECK(diff_rows_build(&r, false, &rows));
    // Unified: hunk(s), "one", -two, +TWO (paired), "three", ..., +six.
    u32 hunks = 0, dels = 0, ins = 0, paired = 0;
    for (u32 i = 0; i < rows.count; ++i) {
        const DiffRow* w = &rows.data[i];
        hunks += w->kind == DR_HUNK;
        dels += w->kind == DR_DELETE;
        ins += w->kind == DR_INSERT;
        if (w->pair != DR_NONE) {
            ++paired;
            CHECK(rows.data[w->pair].pair == i);
            CHECK(w->kind == DR_DELETE ? rows.data[w->pair].kind == DR_INSERT : rows.data[w->pair].kind == DR_DELETE);
        }
        if (w->kind == DR_DELETE) CHECK(w->a == 1 && w->b == DR_NONE);
    }
    CHECKF(hunks == 2 && dels == 1 && ins == 2 && paired == 2, "hunks %u dels %u ins %u paired %u", hunks, dels, ins, paired);
    CHECK(rows.data[0].kind == DR_HUNK);
    char label[64];
    diff_hunk_label(&r, 0, label, sizeof(label));
    CHECKF(!strcmp(label, "@@ -1,3 +1,3 @@"), "%s", label);

    // Split: the changed line is one DR_CHANGE row; the added line is an insert row.
    CHECK(diff_rows_build(&r, true, &rows));
    u32 changes = 0;
    ins = 0;
    for (u32 i = 0; i < rows.count; ++i) {
        if (rows.data[i].kind == DR_CHANGE) {
            ++changes;
            CHECK(rows.data[i].a == 1 && rows.data[i].b == 1);
        }
        ins += rows.data[i].kind == DR_INSERT;
        CHECK(rows.data[i].kind != DR_DELETE);
    }
    CHECK(changes == 1 && ins == 1);
    vec_free(&rows);
    diff_free(&r);
}

TEST(test_changes_rows_runs, "changes: uneven delete / insert runs") {
    const char* a = "x\na1\na2\na3\ny\n";
    const char* b = "x\nb1\ny\n";
    DiffResult r = {};
    CHECK(diff_lines(&r, a, (u32)strlen(a), b, (u32)strlen(b), 3));
    Vec<DiffRow> rows = {};
    CHECK(diff_rows_build(&r, true, &rows));
    u32 kinds[5] = {};
    for (u32 i = 0; i < rows.count; ++i) ++kinds[rows.data[i].kind];
    CHECKF(kinds[DR_CHANGE] == 1 && kinds[DR_DELETE] == 2 && kinds[DR_INSERT] == 0 && kinds[DR_EQUAL] == 2, "%u %u %u %u",
           kinds[DR_CHANGE], kinds[DR_DELETE], kinds[DR_INSERT], kinds[DR_EQUAL]);
    CHECK(diff_rows_build(&r, false, &rows));
    u32 paired = 0;
    for (u32 i = 0; i < rows.count; ++i) paired += rows.data[i].pair != DR_NONE;
    CHECK(paired == 2);
    vec_free(&rows);
    diff_free(&r);

    DiffResult empty = {};
    CHECK(diff_lines(&empty, "", 0, "", 0, 3));
    CHECK(diff_rows_build(&empty, false, &rows) && rows.count == 0);
    vec_free(&rows);
    diff_free(&empty);
}

TEST(test_changes_binary, "changes: binary detection") {
    const char bin[] = { 'P', 'K', 3, 4, 0, 0, 'x' };
    CHECK(diff_is_binary(bin, sizeof(bin)));
    CHECK(!diff_is_binary(A, (u32)strlen(A)));
    CHECK(!diff_is_binary("", 0));
}
