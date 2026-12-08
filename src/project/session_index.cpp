// Search index for Search all chats (project/session_index.h).
#include "project/session_index.h"
#include "zc/fileio.h"
#include "zc/jobs.h"
#include "zc/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr u32 BUILD_THREADS_MAX = 16;

// Runs build(i, scratch) for i in [0, n) on up to BUILD_THREADS_MAX job workers, each using scratch of its own.
template <class F> void build_parallel(u32 n, const F& build) {
    if (!n) return;
    SessionSearchScratch* scratch = (SessionSearchScratch*)calloc(BUILD_THREADS_MAX, sizeof(SessionSearchScratch));
    if (!scratch) return;
    std::atomic<u8> taken[BUILD_THREADS_MAX];
    for (std::atomic<u8>& t : taken) t.store(0, std::memory_order_relaxed);
    job_for(n, 1, BUILD_THREADS_MAX, [&](u32 lo, u32 hi) {
        // At most BUILD_THREADS_MAX blocks run at once, so a free slot always turns up.
        u32 slot = 0;
        for (;; slot = (slot + 1) % BUILD_THREADS_MAX) {
            u8 expected = 0;
            if (taken[slot].compare_exchange_strong(expected, 1, std::memory_order_acquire)) break;
        }
        for (u32 i = lo; i < hi; ++i) build(i, &scratch[slot]);
        taken[slot].store(0, std::memory_order_release);
    });
    for (u32 i = 0; i < BUILD_THREADS_MAX; ++i) session_search_scratch_free(&scratch[i]);
    free(scratch);
}

// Index docs are kept for the app's lifetime: drop the growth slack once built.
template <class T> void vec_fit(Vec<T>* v) {
    if (!v->count) {
        vec_free(v);
        return;
    }
    if (v->cap == v->count) return;
    if (T* p = (T*)realloc(v->data, (size_t)v->count * sizeof(T))) {
        v->data = p;
        v->cap = v->count;
    }
}

void doc_fit(SessionSearchDoc* d) {
    vec_fit(&d->targets);
    vec_fit(&d->text);
}

u64 id_key(const char* project, const char* id) {
    char buf[20 + SESSION_ID_CAP + 2];
    snprintf(buf, sizeof(buf), "%s/%s", project, id);
    return hash64_str(buf);
}

void build_entry(SessionIndexEntry* e, SessionSearchScratch* sc) {
    e->parsed = false;
    e->doc.targets.count = 0;
    e->doc.text.count = 0;
    e->doc.has_content = false;
    char path[PATH_CAP];
    if (!session_path(e->header.project, e->header.id, path, sizeof(path))) return;
    u32 len = 0;
    char* text = file_read_all(path, SESSION_FILE_MAX, &len);
    if (!text) return;
    SessionHeader fh = {};
    if (session_parse_search_jsonl(text, len, &fh, &sc->tr, sc)) {
        e->parsed = true;
        session_doc_build(&sc->tr, nullptr, false, sc, &e->doc);
        doc_fit(&e->doc);
    }
    free(text);
}

struct SizedEntry {
    u64 size;
    u32 entry;
};

int cmp_size_desc(const void* a, const void* b) {
    const u64 x = ((const SizedEntry*)a)->size, y = ((const SizedEntry*)b)->size;
    return x != y ? (x > y ? -1 : 1) : 0;
}

// Drops entries the refresh `gen` didn't list, keeping `order` / `todo` indices valid, and rebuilds the id map.
void drop_unseen(SessionIndex* ix, u32 gen, Vec<u32>* todo) {
    Vec<u32> remap = {};
    if (!vec_reserve(&remap, ix->entries.count)) return;
    u32 n = 0;
    for (u32 i = 0; i < ix->entries.count; ++i) {
        SessionIndexEntry* e = &ix->entries.data[i];
        if (e->seen != gen) {
            session_doc_free(&e->doc);
            remap.data[i] = ~0u;
            continue;
        }
        remap.data[i] = n;
        if (n != i) ix->entries.data[n] = *e;
        ++n;
    }
    ix->entries.count = n;
    for (u32 k = 0; k < ix->order.count; ++k) ix->order.data[k] = remap.data[ix->order.data[k]];
    for (u32 k = 0; k < todo->count; ++k) todo->data[k] = remap.data[todo->data[k]];
    vec_free(&remap);
    hm_clear(&ix->by_id);
    for (u32 i = 0; i < ix->entries.count; ++i)
        hm_put(&ix->by_id, id_key(ix->entries.data[i].header.project, ix->entries.data[i].header.id), i);
}

const SessionIndexOpen* find_open(const SessionIndex* ix, const char* project, const char* id) {
    for (u32 i = 0; i < ix->open.count; ++i)
        if (!strcmp(ix->open.data[i].project, project) && !strcmp(ix->open.data[i].id, id)) return &ix->open.data[i];
    return nullptr;
}

bool is_cancelled(const SessionSearchOpts* o) {
    return o->cancel_gen && o->cancel_gen->load(std::memory_order_relaxed) != o->expected_gen;
}

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xFF51AFD7ED558CCDull;
}

}  // namespace

void session_index_refresh(SessionIndex* ix, const SessionProjectDesc* projects, u32 count) {
    const u32 gen = ++ix->gen;
    ix->order.count = 0;
    ix->projects.count = 0;
    Vec<SessionHeader> list = {};
    Vec<u32> todo = {};
    for (u32 pi = 0; pi < count; ++pi) {
        SessionIndexProject pr = {};
        pr.desc = projects[pi];
        pr.first = ix->order.count;
        session_list(projects[pi].id, &list);
        for (u32 si = 0; si < list.count; ++si) {
            const SessionHeader* h = &list.data[si];
            const u64 key = id_key(h->project, h->id);
            u32 ei = ~0u;
            SessionIndexEntry* e = nullptr;
            if (hm_get(&ix->by_id, key, &ei) && ei < ix->entries.count && !strcmp(ix->entries.data[ei].header.id, h->id) &&
                !strcmp(ix->entries.data[ei].header.project, h->project)) {
                e = &ix->entries.data[ei];
                if (e->seen == gen) continue;   // the same project listed twice
                if (e->header.mtime_ms != h->mtime_ms || e->header.file_size != h->file_size) vec_push(&todo, ei);
            } else {
                e = vec_push(&ix->entries);
                if (!e) continue;
                ei = ix->entries.count - 1;
                hm_put(&ix->by_id, key, ei);
                vec_push(&todo, ei);
            }
            e->header = *h;     // title / flags change without new content (pin and archive keep the file time)
            e->seen = gen;
            vec_push(&ix->order, ei);
        }
        pr.count = ix->order.count - pr.first;
        vec_push(&ix->projects, pr);
    }
    vec_free(&list);

    u32 seen = 0;
    for (u32 i = 0; i < ix->entries.count; ++i) seen += ix->entries.data[i].seen == gen;
    if (seen != ix->entries.count) drop_unseen(ix, gen, &todo);

    // Biggest files first so the workers finish together.
    Vec<SizedEntry> work = {};
    if (vec_reserve(&work, todo.count)) {
        for (u32 k = 0; k < todo.count; ++k) work.data[k] = { ix->entries.data[todo.data[k]].header.file_size, todo.data[k] };
        work.count = todo.count;
        qsort(work.data, work.count, sizeof(SizedEntry), cmp_size_desc);
    }
    build_parallel(work.count, [&](u32 k, SessionSearchScratch* sc) { build_entry(&ix->entries.data[work.data[k].entry], sc); });
    ix->rebuilt = work.count;
    vec_free(&work);
    vec_free(&todo);
}

void session_index_set_open(SessionIndex* ix, const SessionIndexOpenIn* in, u32 count) {
    struct Todo { u32 next, in; };
    Vec<SessionIndexOpen> next = {};
    Vec<Todo> todo = {};
    for (u32 i = 0; i < count; ++i) {
        SessionIndexOpen* old = (SessionIndexOpen*)find_open(ix, in[i].project, in[i].id);
        if (!in[i].snap && (!old || old->key != in[i].key)) continue;   // nothing to build it from
        SessionIndexOpen o = {};
        if (old) {
            o.doc = old->doc;   // reuse its buffers
            old->doc = {};
            o.header = old->header;
            o.running = old->running;
        }
        str_copy(o.project, sizeof(o.project), in[i].project);
        str_copy(o.id, sizeof(o.id), in[i].id);
        o.key = in[i].key;
        if (in[i].snap) {
            o.header = in[i].snap->header;
            o.running = in[i].snap->running;
        }
        if (!vec_push(&next, o)) {
            session_doc_free(&o.doc);
            continue;
        }
        if (in[i].snap) vec_push(&todo, Todo{ next.count - 1, i });
    }
    for (u32 i = 0; i < ix->open.count; ++i) session_doc_free(&ix->open.data[i].doc);
    vec_free(&ix->open);
    ix->open = next;

    build_parallel(todo.count, [&](u32 k, SessionSearchScratch* sc) {
        const SessionOpenSnap* snap = in[todo.data[k].in].snap;
        session_doc_build(&snap->tr, snap->has_live ? &snap->live : nullptr, snap->running, sc,
                          &ix->open.data[todo.data[k].next].doc);
    });
    vec_free(&todo);
}

bool session_index_search(const SessionIndex* ix, const SessionSearchOpts* opts, Vec<ChatMatch>* tmp,
                          SessionSearchResult* out) {
    session_search_result_clear(out);
    if (!opts || !opts->query || !opts->query_len || !tmp) return true;
    const char* q = opts->query;
    const u32 qlen = opts->query_len;

    Vec<u8> used = {};
    if (ix->open.count && vec_reserve(&used, ix->open.count)) {
        used.count = ix->open.count;
        memset(used.data, 0, used.count);
    }
    auto search_open = [&](const SessionIndexOpen* o, const SessionHeader* hdr, const char* project_name) {
        if (!opts->include_archived && (hdr->flags & SESSION_ARCHIVED)) return;
        if (!hdr->title[0] && !o->doc.has_content) return;
        ++out->sessions_scanned;
        session_doc_search(&o->doc, hdr, project_name, q, qlen, opts->case_sensitive, opts->whole_word, tmp, out);
    };

    for (u32 pi = 0; pi < ix->projects.count; ++pi) {
        const SessionIndexProject* pr = &ix->projects.data[pi];
        for (u32 k = 0; k < pr->count; ++k) {
            if (is_cancelled(opts)) {
                vec_free(&used);
                return false;
            }
            const SessionIndexEntry* e = &ix->entries.data[ix->order.data[pr->first + k]];
            if (const SessionIndexOpen* o = find_open(ix, pr->desc.id, e->header.id)) {
                if (used.count) used.data[o - ix->open.data] = 1;
                SessionHeader merged = o->header;
                if (e->header.mtime_ms > merged.mtime_ms) merged.mtime_ms = e->header.mtime_ms;
                search_open(o, &merged, pr->desc.name);
                continue;
            }
            if (!e->parsed) continue;
            if (!opts->include_archived && (e->header.flags & SESSION_ARCHIVED)) continue;
            if (!e->header.title[0] && !e->doc.has_content) continue;
            ++out->sessions_scanned;
            session_doc_search(&e->doc, &e->header, pr->desc.name, q, qlen, opts->case_sensitive, opts->whole_word,
                               tmp, out);
        }
        // Open sessions of this project that aren't on disk yet.
        for (u32 i = 0; i < ix->open.count; ++i) {
            const SessionIndexOpen* o = &ix->open.data[i];
            if ((used.count && used.data[i]) || strcmp(o->project, pr->desc.id)) continue;
            if (used.count) used.data[i] = 1;
            search_open(o, &o->header, pr->desc.name);
        }
    }
    vec_free(&used);
    session_search_sort_groups(out);
    return !is_cancelled(opts);
}

void session_index_free(SessionIndex* ix) {
    for (u32 i = 0; i < ix->entries.count; ++i) session_doc_free(&ix->entries.data[i].doc);
    for (u32 i = 0; i < ix->open.count; ++i) session_doc_free(&ix->open.data[i].doc);
    vec_free(&ix->entries);
    vec_free(&ix->order);
    vec_free(&ix->projects);
    vec_free(&ix->open);
    hm_free(&ix->by_id);
    *ix = {};
}

u64 session_open_key(const SessionHeader* h, const Transcript* tr, const StreamAccum* live, bool running, u32 tr_gen) {
    u64 k = mix(0, tr_gen);
    k = mix(k, running);
    if (h) {
        k = mix(k, hash64_str(h->title));
        k = mix(k, h->flags);
        k = mix(k, h->mtime_ms);
    }
    if (tr) {
        k = mix(k, tr->msgs.count);
        k = mix(k, tr->parts.count);
        k = mix(k, tr->pool.size);
        for (u32 i = 0; i < tr->parts.count; ++i) k = mix(k, tr->parts.data[i].flags);
    }
    if (live) {
        k = mix(k, live->count);
        k = mix(k, live->error);
        k = mix(k, hash64_str(live->error_msg));
        for (u32 b = 0; b < live->count && b < STREAM_MAX_BLOCKS; ++b) {
            const StreamBlock* sb = &live->blocks[b];
            k = mix(k, ((u64)sb->kind << 16) | ((u64)sb->flags << 8) | (u64)sb->open);
            k = mix(k, sb->text.count);
        }
    }
    return k;
}

bool session_search_all(const SessionSearchOpts* opts, SessionSearchScratch* sc, SessionSearchResult* out) {
    session_search_result_clear(out);
    if (!opts || !opts->query || !opts->query_len || !sc) return true;
    if (is_cancelled(opts)) return false;
    SessionIndex ix = {};
    session_index_refresh(&ix, opts->projects, opts->project_count);
    Vec<SessionIndexOpenIn> in = {};
    for (u32 i = 0; i < opts->open_snap_count; ++i) {
        SessionIndexOpenIn o = {};
        str_copy(o.project, sizeof(o.project), opts->open_snaps[i].header.project);
        str_copy(o.id, sizeof(o.id), opts->open_snaps[i].header.id);
        o.snap = &opts->open_snaps[i];
        vec_push(&in, o);
    }
    session_index_set_open(&ix, in.data, in.count);
    vec_free(&in);
    const bool ok = session_index_search(&ix, opts, &sc->tmp, out);
    session_index_free(&ix);
    return ok;
}
