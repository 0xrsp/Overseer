// Myers line / word diff (text/diff.h). Lines and words are compared by 64-bit FNV-1a hashes.
#include "text/diff.h"
#include <stdio.h>
#include <string.h>

static u64 fnv(const char* s, u32 n) {
    u64 h = 0xcbf29ce484222325ull;
    for (u32 i = 0; i < n; ++i) h = (h ^ (u8)s[i]) * 0x100000001b3ull;
    return h;
}

static bool push_op(Vec<DiffOp>* out, u8 kind, u32 a, u32 b) { return vec_push(out, DiffOp{ kind, a, b }); }

// Edit script for A[0..n) -> B[0..m), appended to out in order. Indices are offset by a0 / b0.
static bool myers(const u64* A, u32 n, const u64* B, u32 m, u32 a0, u32 b0, u32 max_d, Vec<DiffOp>* out, bool* truncated) {
    u32 pre = 0;
    while (pre < n && pre < m && A[pre] == B[pre]) ++pre;
    u32 suf = 0;
    while (suf < n - pre && suf < m - pre && A[n - 1 - suf] == B[m - 1 - suf]) ++suf;
    for (u32 i = 0; i < pre; ++i)
        if (!push_op(out, DIFF_EQUAL, a0 + i, b0 + i)) return false;
    const u64* a = A + pre;
    const u64* b = B + pre;
    const i32 N = (i32)(n - pre - suf), M = (i32)(m - pre - suf);
    const u32 mid = out->count;
    bool ok = true;
    if (N == 0 || M == 0) {
        for (i32 i = 0; i < N && ok; ++i) ok = push_op(out, DIFF_DELETE, a0 + pre + (u32)i, b0 + pre);
        for (i32 j = 0; j < M && ok; ++j) ok = push_op(out, DIFF_INSERT, a0 + pre + (u32)N, b0 + pre + (u32)j);
    } else {
        const i32 dmax = (i32)((u64)N + (u64)M < max_d ? (u32)(N + M) : max_d);
        Vec<i32> v = {}, trace = {};
        ok = vec_reserve(&v, (u32)(2 * dmax + 3));
        if (ok) v.count = (u32)(2 * dmax + 3);
        const i32 off = dmax + 1;
        i32 found = -1;
        if (ok) {
            v.data[off + 1] = 0;
            for (i32 d = 0; d <= dmax && found < 0 && ok; ++d) {
                for (i32 k = -d; k <= d; k += 2) {
                    i32 x = (k == -d || (k != d && v.data[off + k - 1] < v.data[off + k + 1])) ? v.data[off + k + 1] : v.data[off + k - 1] + 1;
                    i32 y = x - k;
                    while (x < N && y < M && a[x] == b[y]) { ++x; ++y; }
                    v.data[off + k] = x;
                    if (x >= N && y >= M) found = d;
                }
                ok = vec_append(&trace, v.data + off - d, (u32)(2 * d + 1));     // trace of d starts at d*d
            }
        }
        if (ok && found >= 0) {
            // Backtrack from (N, M), collecting the ops in reverse.
            const u32 rev = out->count;
            i32 x = N, y = M;
            for (i32 d = found; d > 0 && ok; --d) {
                const i32* vp = trace.data + (d - 1) * (d - 1) + (d - 1);   // vp[k] for k in [-(d-1), d-1]
                const i32 k = x - y;
                const bool down = k == -d || (k != d && vp[k - 1] < vp[k + 1]);
                const i32 pk = down ? k + 1 : k - 1;
                const i32 px = vp[pk], py = px - pk;
                while (x > px + (down ? 0 : 1) && y > py + (down ? 1 : 0) && ok) {
                    --x;
                    --y;
                    ok = push_op(out, DIFF_EQUAL, a0 + pre + (u32)x, b0 + pre + (u32)y);
                }
                if (down) ok = ok && push_op(out, DIFF_INSERT, a0 + pre + (u32)px, b0 + pre + (u32)py);
                else ok = ok && push_op(out, DIFF_DELETE, a0 + pre + (u32)px, b0 + pre + (u32)py);
                x = px;
                y = py;
            }
            while (x > 0 && y > 0 && ok) {
                --x;
                --y;
                ok = push_op(out, DIFF_EQUAL, a0 + pre + (u32)x, b0 + pre + (u32)y);
            }
            for (u32 i = rev, j = out->count; ok && i + 1 < j; ++i, --j) {
                const DiffOp t = out->data[i];
                out->data[i] = out->data[j - 1];
                out->data[j - 1] = t;
            }
        } else if (ok) {        // over the cap: replace the middle wholesale
            *truncated = true;
            out->count = mid;
            for (i32 i = 0; i < N && ok; ++i) ok = push_op(out, DIFF_DELETE, a0 + pre + (u32)i, b0 + pre);
            for (i32 j = 0; j < M && ok; ++j) ok = push_op(out, DIFF_INSERT, a0 + pre + (u32)N, b0 + pre + (u32)j);
        }
        vec_free(&v);
        vec_free(&trace);
    }
    for (u32 i = 0; i < suf && ok; ++i) ok = push_op(out, DIFF_EQUAL, a0 + n - suf + i, b0 + m - suf + i);
    return ok;
}

static bool split_lines(const char* s, u32 len, Vec<DiffLine>* out, Vec<u64>* hashes) {
    out->count = 0;
    hashes->count = 0;
    u32 i = 0;
    while (i < len) {
        const char* nl = (const char*)memchr(s + i, '\n', len - i);
        const u32 e = nl ? (u32)(nl - s) : len;
        u32 n = e - i;
        if (n && s[i + n - 1] == '\r') --n;
        if (!vec_push(out, DiffLine{ i, n }) || !vec_push(hashes, fnv(s + i, n))) return false;
        i = e + 1;
    }
    return true;
}

static bool build_hunks(DiffResult* r, u32 context) {
    const DiffOp* ops = r->ops.data;
    const u32 n = r->ops.count;
    u32 i = 0;
    while (i < n) {
        while (i < n && ops[i].kind == DIFF_EQUAL) ++i;
        if (i == n) break;
        const u32 first = i > context ? i - context : 0;
        u32 last_change = i;
        u32 j = i;
        while (j < n) {
            if (ops[j].kind != DIFF_EQUAL) last_change = j;
            else if (j - last_change > 2 * context) break;
            ++j;
        }
        u32 end = last_change + 1 + context;
        if (end > n) end = n;
        DiffHunk h = {};
        h.first_op = first;
        h.op_count = end - first;
        h.a_start = ops[first].a_line;
        h.b_start = ops[first].b_line;
        for (u32 k = first; k < end; ++k) {
            if (ops[k].kind != DIFF_INSERT) ++h.a_count;
            if (ops[k].kind != DIFF_DELETE) ++h.b_count;
        }
        if (!vec_push(&r->hunks, h)) return false;
        i = end;
    }
    return true;
}

// Lines are matched by hash: a crafted line whose hash collides with another must not be shown as unchanged.
// "Equal" pairs whose bytes differ become a delete + an insert.
static bool verify_equal(DiffResult* r, const char* a, const char* b) {
    u32 bad = 0;
    auto same = [&](const DiffOp& op) {
        const DiffLine& x = r->a.data[op.a_line];
        const DiffLine& y = r->b.data[op.b_line];
        return x.len == y.len && !memcmp(a + x.off, b + y.off, x.len);
    };
    for (u32 i = 0; i < r->ops.count; ++i)
        if (r->ops.data[i].kind == DIFF_EQUAL && !same(r->ops.data[i])) ++bad;
    if (!bad) return true;
    Vec<DiffOp> fixed = {};
    bool ok = vec_reserve(&fixed, r->ops.count + bad);
    for (u32 i = 0; i < r->ops.count && ok; ++i) {
        const DiffOp op = r->ops.data[i];
        if (op.kind != DIFF_EQUAL || same(op)) {
            ok = push_op(&fixed, op.kind, op.a_line, op.b_line);
        } else {
            ok = push_op(&fixed, DIFF_DELETE, op.a_line, op.b_line) && push_op(&fixed, DIFF_INSERT, op.a_line + 1, op.b_line);
        }
    }
    if (ok) {
        vec_free(&r->ops);
        r->ops = fixed;
    } else {
        vec_free(&fixed);
    }
    return ok;
}

bool diff_lines(DiffResult* r, const char* a, u32 a_len, const char* b, u32 b_len, u32 context, u32 max_d) {
    r->ops.count = r->hunks.count = 0;
    r->truncated = false;
    if (!a) {
        a = "";
        a_len = 0;
    }
    if (!b) {
        b = "";
        b_len = 0;
    }
    Vec<u64> ha = {}, hb = {};
    bool ok = split_lines(a, a_len, &r->a, &ha) && split_lines(b, b_len, &r->b, &hb) &&
              myers(ha.data, ha.count, hb.data, hb.count, 0, 0, max_d, &r->ops, &r->truncated) && verify_equal(r, a, b) &&
              build_hunks(r, context);
    vec_free(&ha);
    vec_free(&hb);
    return ok;
}

void diff_free(DiffResult* r) {
    vec_free(&r->a);
    vec_free(&r->b);
    vec_free(&r->ops);
    vec_free(&r->hunks);
    *r = {};
}

void diff_unified(const DiffResult* r, const char* a, const char* b, const char* a_name, const char* b_name, Vec<char>* out) {
    char line[256];
    int n = snprintf(line, sizeof(line), "--- %s\n+++ %s\n", a_name ? a_name : "a", b_name ? b_name : "b");
    if (n > 0) vec_append(out, line, (u32)(n < (int)sizeof(line) ? n : (int)sizeof(line) - 1));
    for (u32 h = 0; h < r->hunks.count; ++h) {
        const DiffHunk* hk = &r->hunks.data[h];
        n = snprintf(line, sizeof(line), "@@ -%u,%u +%u,%u @@\n", hk->a_count ? hk->a_start + 1 : hk->a_start, hk->a_count,
                     hk->b_count ? hk->b_start + 1 : hk->b_start, hk->b_count);
        if (n > 0) vec_append(out, line, (u32)n);
        for (u32 k = hk->first_op; k < hk->first_op + hk->op_count; ++k) {
            const DiffOp* op = &r->ops.data[k];
            const DiffLine* l = op->kind == DIFF_INSERT ? &r->b.data[op->b_line] : &r->a.data[op->a_line];
            const char* src = op->kind == DIFF_INSERT ? b : a;
            const char mark = op->kind == DIFF_EQUAL ? ' ' : op->kind == DIFF_DELETE ? '-' : '+';
            vec_push(out, mark);
            vec_append(out, src + l->off, l->len);
            vec_push(out, '\n');
        }
    }
}

// ---- words ---------------------------------------------------------------------------------------------

static bool word_char(char c) {
    return ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= '0' && c <= '9') || c == '_' || (u8)c >= 0x80;
}

static bool split_words(const char* s, u32 len, Vec<DiffRange>* units, Vec<u64>* hashes) {
    units->count = hashes->count = 0;
    u32 i = 0;
    while (i < len) {
        u32 e = i + 1;
        if (word_char(s[i])) while (e < len && word_char(s[e])) ++e;
        else if (s[i] == ' ' || s[i] == '\t') while (e < len && (s[e] == ' ' || s[e] == '\t')) ++e;
        if (!vec_push(units, DiffRange{ i, e - i }) || !vec_push(hashes, fnv(s + i, e - i))) return false;
        i = e;
    }
    return true;
}

static bool add_range(Vec<DiffRange>* out, DiffRange r) {
    if (out->count) {
        DiffRange* l = &out->data[out->count - 1];
        if (l->off + l->len == r.off) {
            l->len += r.len;
            return true;
        }
    }
    return vec_push(out, r);
}

bool diff_words(const char* a, u32 a_len, const char* b, u32 b_len, Vec<DiffRange>* a_out, Vec<DiffRange>* b_out) {
    a_out->count = b_out->count = 0;
    Vec<DiffRange> ua = {}, ub = {};
    Vec<u64> ha = {}, hb = {};
    Vec<DiffOp> ops = {};
    bool truncated = false;
    bool ok = split_words(a, a_len, &ua, &ha) && split_words(b, b_len, &ub, &hb) &&
              myers(ha.data, ha.count, hb.data, hb.count, 0, 0, 200, &ops, &truncated);
    if (ok && truncated) {
        if (a_len) ok = vec_push(a_out, DiffRange{ 0, a_len });
        if (b_len && ok) ok = vec_push(b_out, DiffRange{ 0, b_len });
    } else {
        for (u32 i = 0; i < ops.count && ok; ++i) {
            if (ops.data[i].kind == DIFF_DELETE) ok = add_range(a_out, ua.data[ops.data[i].a_line]);
            else if (ops.data[i].kind == DIFF_INSERT) ok = add_range(b_out, ub.data[ops.data[i].b_line]);
        }
    }
    vec_free(&ua);
    vec_free(&ub);
    vec_free(&ha);
    vec_free(&hb);
    vec_free(&ops);
    return ok;
}
