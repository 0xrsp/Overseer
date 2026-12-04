// Checkpoints (agent/checkpoint.h): save before write, changed files, diff base, rewind, persistence, torn index.
#include "agent/checkpoint.h"
#include "agent/fsutil.h"
#include "core/json.h"
#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put(const char* path, const char* text) {
    char err[256];
    const bool ok = fs_write_atomic(path, text, (u32)strlen(text), err, sizeof(err));
    CHECKF(ok, "write %s: %s", path, err);
}

static bool content_is(const char* path, const char* text) {
    u32 len = 0;
    char* d = test_read_file(path, &len);
    const bool ok = d && len == strlen(text) && !memcmp(d, text, len);
    free(d);
    return ok;
}

static bool exists(const char* path) {
    FsStat st;
    return fs_stat(path, &st);
}

TEST(test_checkpoint_roundtrip, "agent: checkpoint write -> rewind round trip") {
    char dir[PATH_CAP], a[PATH_CAP], b[PATH_CAP], err[256];
    test_temp_path8("cp1\\store", dir, sizeof(dir));
    test_temp_path8("cp1\\files\\a.txt", a, sizeof(a));
    test_temp_path8("cp1\\files\\sub\\b.txt", b, sizeof(b));
    put(a, "v1");

    Checkpoints cp;
    CHECKF(cp_open(&cp, dir, err, sizeof(err)), "cp_open: %s", err);
    cp_begin_turn(&cp, 1);
    CHECK(cp_before_write(&cp, a, err, sizeof(err)));
    put(a, "v2");
    CHECK(cp_before_write(&cp, a, err, sizeof(err)));     // same turn: no second entry
    CHECK(cp_before_write(&cp, b, err, sizeof(err)));
    put(b, "new");
    cp_begin_turn(&cp, 2);
    CHECK(cp_before_write(&cp, a, err, sizeof(err)));
    put(a, "v3");
    CHECK(cp.entries.count == 3);

    Vec<char> list = {};
    CHECK(cp_changed_files(&cp, 1, &list) == 2);
    CHECK(list.count && !strcmp(list.data, a));
    list.count = 0;
    CHECK(cp_changed_files(&cp, 2, &list) == 1);
    list.count = 0;
    CHECK(cp_changed_files(&cp, 3, &list) == 0);
    vec_free(&list);

    Vec<char> orig = {};
    bool existed = false;
    CHECK(cp_original(&cp, a, 1, &orig, &existed) && existed && orig.count == 2 && !memcmp(orig.data, "v1", 2));
    CHECK(cp_original(&cp, a, 2, &orig, &existed) && existed && orig.count == 2 && !memcmp(orig.data, "v2", 2));
    CHECK(cp_original(&cp, b, 1, &orig, &existed) && !existed);
    CHECK(!cp_original(&cp, b, 2, &orig, &existed));
    cp_close(&cp);

    // Persistence: the index is replayed on open.
    CHECK(cp_open(&cp, dir, err, sizeof(err)));
    CHECK(cp.entries.count == 3);
    CHECK(cp_original(&cp, a, 1, &orig, &existed) && orig.count == 2 && !memcmp(orig.data, "v1", 2));

    Vec<char> report = {};
    CHECK(cp_rewind(&cp, 2, &report));
    CHECK(content_is(a, "v2"));
    CHECK(content_is(b, "new"));
    CHECK(cp.entries.count == 2);
    CHECK(cp_rewind(&cp, 1, &report));
    CHECK(content_is(a, "v1"));
    CHECK(!exists(b));
    CHECK(cp.entries.count == 0);
    CHECK(report.count && strstr(report.data, "deleted"));
    cp_close(&cp);

    // Rewinds are logged: reopening doesn't resurrect voided entries.
    CHECK(cp_open(&cp, dir, err, sizeof(err)));
    CHECK(cp.entries.count == 0);
    // Turn numbers can be reused after a rewind.
    cp_begin_turn(&cp, 1);
    CHECK(cp_before_write(&cp, a, err, sizeof(err)));
    put(a, "again");
    CHECK(cp_rewind(&cp, 1, nullptr));
    CHECK(content_is(a, "v1"));
    cp_close(&cp);
    vec_free(&orig);
    vec_free(&report);
}

TEST(test_checkpoint_torn_index, "agent: checkpoint index with a torn line") {
    char dir[PATH_CAP], a[PATH_CAP], index[PATH_CAP], err[256];
    test_temp_path8("cp2\\store", dir, sizeof(dir));
    test_temp_path8("cp2\\a.txt", a, sizeof(a));
    put(a, "one");
    Checkpoints cp;
    CHECK(cp_open(&cp, dir, err, sizeof(err)));
    cp_begin_turn(&cp, 1);
    CHECK(cp_before_write(&cp, a, err, sizeof(err)));
    put(a, "two");
    cp_close(&cp);

    // Simulate a crash in the middle of an index line, plus garbage lines.
    snprintf(index, sizeof(index), "%s\\index.log", dir);
    u32 len = 0;
    char* text = test_read_file(index, &len);
    CHECK(text != nullptr);
    Vec<char> torn = {};
    buf_append(&torn, text, len);
    buf_append(&torn, "x 1 junk\nw 9 zz", 15);
    free(text);
    put(index, torn.data);
    vec_free(&torn);

    CHECK(cp_open(&cp, dir, err, sizeof(err)));
    CHECK(cp.entries.count == 1);
    cp_begin_turn(&cp, 2);
    CHECK(cp_before_write(&cp, a, err, sizeof(err)));
    put(a, "three");
    cp_close(&cp);
    CHECK(cp_open(&cp, dir, err, sizeof(err)));
    CHECK(cp.entries.count == 2);
    CHECK(cp_rewind(&cp, 1, nullptr));
    CHECK(content_is(a, "one"));
    cp_close(&cp);
}
