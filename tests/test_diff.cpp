#include "test.h"
#include "text/diff.h"
#include <stdio.h>
#include <string.h>

// Replays the edit script: the EQUAL / DELETE lines must spell a, the EQUAL / INSERT lines b.
static bool script_valid(const DiffResult* r, const char* a, const char* b) {
    u32 ai = 0, bi = 0;
    for (u32 i = 0; i < r->ops.count; ++i) {
        const DiffOp* op = &r->ops.data[i];
        if (op->kind != DIFF_INSERT) {
            if (op->a_line != ai++) return false;
        }
        if (op->kind != DIFF_DELETE) {
            if (op->b_line != bi++) return false;
        }
        if (op->kind == DIFF_EQUAL) {
            const DiffLine* la = &r->a.data[op->a_line];
            const DiffLine* lb = &r->b.data[op->b_line];
            if (la->len != lb->len || memcmp(a + la->off, b + lb->off, la->len)) return false;
        }
    }
    return ai == r->a.count && bi == r->b.count;
}

static u32 changes(const DiffResult* r) {
    u32 n = 0;
    for (u32 i = 0; i < r->ops.count; ++i) n += r->ops.data[i].kind != DIFF_EQUAL;
    return n;
}

TEST(test_diff_basic, "text: diff hunks and unified output") {
    DiffResult r = {};
    const char* a = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n";
    CHECK(diff_lines(&r, a, (u32)strlen(a), a, (u32)strlen(a)));
    CHECK(r.hunks.count == 0 && changes(&r) == 0 && r.a.count == 10);

    const char* b = "1\n2\n3\n4\nfive\n6\n7\n8\n9\n10\n";
    CHECK(diff_lines(&r, a, (u32)strlen(a), b, (u32)strlen(b)));
    CHECK(script_valid(&r, a, b) && changes(&r) == 2);
    CHECKF(r.hunks.count == 1, "hunks %u", r.hunks.count);
    if (r.hunks.count == 1) {
        const DiffHunk* h = &r.hunks.data[0];
        CHECKF(h->a_start == 1 && h->a_count == 7 && h->b_start == 1 && h->b_count == 7, "%u,%u %u,%u", h->a_start, h->a_count,
               h->b_start, h->b_count);
    }
    Vec<char> u = {};
    diff_unified(&r, a, b, "a.txt", "b.txt", &u);
    vec_push(&u, '\0');
    CHECKF(!strcmp(u.data, "--- a.txt\n+++ b.txt\n@@ -2,7 +2,7 @@\n 2\n 3\n 4\n-5\n+five\n 6\n 7\n 8\n"), "%s", u.data);
    vec_free(&u);

    // Changes far apart: two hunks; close together: one.
    const char* c = "x\n2\n3\n4\n5\n6\n7\n8\n9\ny\n";
    CHECK(diff_lines(&r, a, (u32)strlen(a), c, (u32)strlen(c), 2));
    CHECK(script_valid(&r, a, c) && r.hunks.count == 2);
    CHECK(diff_lines(&r, a, (u32)strlen(a), c, (u32)strlen(c), 5));
    CHECK(r.hunks.count == 1);

    // Insert at the start, delete at the end, empty sides, CRLF vs LF.
    const char* d = "0\n1\n2\n3\n4\n5\n6\n7\n8\n9\n";
    CHECK(diff_lines(&r, a, (u32)strlen(a), d, (u32)strlen(d)) && script_valid(&r, a, d) && changes(&r) == 2);
    CHECK(diff_lines(&r, "", 0, a, (u32)strlen(a)) && script_valid(&r, "", a) && changes(&r) == 10 && r.hunks.count == 1);
    CHECK(diff_lines(&r, a, (u32)strlen(a), "", 0) && script_valid(&r, a, "") && changes(&r) == 10);
    CHECK(diff_lines(&r, "a\r\nb\r\n", 6, "a\nb", 3) && changes(&r) == 0);
    diff_free(&r);
}

TEST(test_diff_random, "text: diff scripts replay, cap falls back to replace") {
    DiffResult r = {};
    u32 seed = 99;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
    char a[4096], b[4096];
    for (u32 round = 0; round < 300; ++round) {
        u32 na = 0, nb = 0;
        const u32 la = rnd() % 60, lb = rnd() % 60;
        for (u32 i = 0; i < la; ++i) na += (u32)snprintf(a + na, sizeof(a) - na, "%u\n", rnd() % 6);
        for (u32 i = 0; i < lb; ++i) nb += (u32)snprintf(b + nb, sizeof(b) - nb, "%u\n", rnd() % 6);
        const u32 cap = round % 3 == 0 ? 3 : DIFF_DEFAULT_MAX_D;
        CHECK(diff_lines(&r, a, na, b, nb, 3, cap));
        CHECKF(script_valid(&r, a, b), "round %u", round);
        if (cap == DIFF_DEFAULT_MAX_D) CHECK(!r.truncated);
    }
    // Over the cap: still a valid script, flagged.
    {
        Vec<char> x = {}, y = {};
        for (u32 i = 0; i < 3000; ++i) {
            char line[32];
            const int n = snprintf(line, sizeof(line), "a%u\n", i);
            vec_append(&x, line, (u32)n);
            const int m = snprintf(line, sizeof(line), "b%u\n", i);
            vec_append(&y, line, (u32)m);
        }
        CHECK(diff_lines(&r, x.data, x.count, y.data, y.count, 3, 100));
        CHECK(r.truncated && script_valid(&r, x.data, y.data) && changes(&r) == 6000);
        vec_free(&x);
        vec_free(&y);
    }
    diff_free(&r);
}

TEST(test_diff_words, "text: diff intra-line word ranges") {
    Vec<DiffRange> ra = {}, rb = {};
    const char* a = "the quick brown fox";
    const char* b = "the slow brown cat!";
    CHECK(diff_words(a, (u32)strlen(a), b, (u32)strlen(b), &ra, &rb));
    CHECKF(ra.count == 2 && rb.count == 2, "%u %u", ra.count, rb.count);
    if (ra.count == 2 && rb.count == 2) {
        CHECK(!strncmp(a + ra.data[0].off, "quick", ra.data[0].len) && ra.data[0].len == 5);
        CHECK(!strncmp(a + ra.data[1].off, "fox", ra.data[1].len) && ra.data[1].len == 3);
        CHECK(!strncmp(b + rb.data[0].off, "slow", rb.data[0].len) && rb.data[0].len == 4);
        CHECK(!strncmp(b + rb.data[1].off, "cat!", rb.data[1].len) && rb.data[1].len == 4);
    }
    CHECK(diff_words("same", 4, "same", 4, &ra, &rb) && ra.count == 0 && rb.count == 0);
    CHECK(diff_words("", 0, "new", 3, &ra, &rb) && ra.count == 0 && rb.count == 1);
    vec_free(&ra);
    vec_free(&rb);
}
