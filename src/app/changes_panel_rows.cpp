// Diff view rows (app/changes_panel_rows.h).
#include "app/changes_panel_rows.h"
#include <stdio.h>

static bool push_row(Vec<DiffRow>* out, u8 kind, u32 a, u32 b, u32 hunk) {
    DiffRow* r = vec_push(out);
    if (!r) return false;
    *r = { kind, a, b, hunk, DR_NONE };
    return true;
}

// One run of non-equal ops [i, j): its deletes and inserts (in order) as rows.
static bool push_run(const DiffResult* r, u32 i, u32 j, bool split, u32 hunk, Vec<DiffRow>* out) {
    u32 dels = 0, ins = 0;
    for (u32 k = i; k < j; ++k) (r->ops.data[k].kind == DIFF_DELETE ? dels : ins)++;
    if (split) {
        u32 d = i, n = i;       // next delete / insert op
        auto next = [&](u32* k, u8 kind) {
            while (*k < j && r->ops.data[*k].kind != kind) ++*k;
            return *k < j ? &r->ops.data[(*k)++] : nullptr;
        };
        for (;;) {
            const DiffOp* a = next(&d, DIFF_DELETE);
            const DiffOp* b = next(&n, DIFF_INSERT);
            if (!a && !b) return true;
            const u8 kind = a && b ? DR_CHANGE : a ? DR_DELETE : DR_INSERT;
            if (!push_row(out, kind, a ? a->a_line : DR_NONE, b ? b->b_line : DR_NONE, hunk)) return false;
        }
    }
    const u32 first = out->count;
    for (u32 pass = 0; pass < 2; ++pass)
        for (u32 k = i; k < j; ++k) {
            const DiffOp* op = &r->ops.data[k];
            if (pass == 0 && op->kind == DIFF_DELETE && !push_row(out, DR_DELETE, op->a_line, DR_NONE, hunk)) return false;
            if (pass == 1 && op->kind == DIFF_INSERT && !push_row(out, DR_INSERT, DR_NONE, op->b_line, hunk)) return false;
        }
    const u32 pairs = dels < ins ? dels : ins;
    for (u32 k = 0; k < pairs; ++k) {
        out->data[first + k].pair = first + dels + k;
        out->data[first + dels + k].pair = first + k;
    }
    return true;
}

bool diff_rows_build(const DiffResult* r, bool split, Vec<DiffRow>* out) {
    out->count = 0;
    for (u32 h = 0; h < r->hunks.count; ++h) {
        const DiffHunk* hk = &r->hunks.data[h];
        if (!push_row(out, DR_HUNK, DR_NONE, DR_NONE, h)) return false;
        const u32 end = hk->first_op + hk->op_count;
        for (u32 i = hk->first_op; i < end && i < r->ops.count;) {
            const DiffOp* op = &r->ops.data[i];
            if (op->kind == DIFF_EQUAL) {
                if (!push_row(out, DR_EQUAL, op->a_line, op->b_line, h)) return false;
                ++i;
                continue;
            }
            u32 j = i;
            while (j < end && j < r->ops.count && r->ops.data[j].kind != DIFF_EQUAL) ++j;
            if (!push_run(r, i, j, split, h, out)) return false;
            i = j;
        }
    }
    return true;
}

void diff_counts(const DiffResult* r, u32* added, u32* deleted) {
    *added = *deleted = 0;
    for (u32 i = 0; i < r->ops.count; ++i) {
        if (r->ops.data[i].kind == DIFF_INSERT) ++*added;
        else if (r->ops.data[i].kind == DIFF_DELETE) ++*deleted;
    }
}

bool diff_count_texts(const char* a, u32 a_len, const char* b, u32 b_len, u32* added, u32* deleted) {
    DiffResult r = {};
    const bool ok = diff_lines(&r, a ? a : "", a_len, b ? b : "", b_len, 0);
    if (ok) diff_counts(&r, added, deleted);
    else *added = *deleted = 0;
    diff_free(&r);
    return ok;
}

void diff_hunk_label(const DiffResult* r, u32 h, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    if (h >= r->hunks.count) return;
    const DiffHunk* k = &r->hunks.data[h];
    snprintf(out, cap, "@@ -%u,%u +%u,%u @@", k->a_count ? k->a_start + 1 : k->a_start, k->a_count,
             k->b_count ? k->b_start + 1 : k->b_start, k->b_count);
}

bool diff_is_binary(const char* s, u32 len) {
    for (u32 i = 0; i < len && i < 8192; ++i)
        if (!s[i]) return true;
    return false;
}
