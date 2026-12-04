#include "llm/stream.h"
#include <string.h>

void accum_init(StreamAccum* a) { memset(a, 0, sizeof(*a)); }

void accum_free(StreamAccum* a) {
    for (u32 i = 0; i < a->count; ++i) {
        vec_free(&a->blocks[i].text);
        vec_free(&a->blocks[i].opaque);
    }
    memset(a, 0, sizeof(*a));
}

static StreamBlock* find_block(StreamAccum* a, u32 index) {
    for (u32 i = a->count; i-- > 0;)
        if (a->blocks[i].index == index) return &a->blocks[i];
    return nullptr;
}

static void append(StreamAccum* a, Vec<char>* v, const char* s, u32 n) {
    if (!n) return;
    if ((u64)v->count + n + 1 > STREAM_MAX_BLOCK_BYTES || !vec_reserve(v, v->count + n + 1)) {
        ++a->dropped;
        return;
    }
    memcpy(v->data + v->count, s, n);
    v->count += n;
    v->data[v->count] = 0;
}

static void copy_cstr(char* out, u32 cap, const char* s, u32 n) {
    if (!s) { out[0] = 0; return; }
    if (n == 0xFFFFFFFFu) n = (u32)strnlen(s, cap - 1);
    if (n >= cap) n = cap - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

void accum_on_event(StreamAccum* a, const StreamEvent* ev) {
    switch (ev->kind) {
        case SEV_START:
            a->started = true;
            if (ev->text) copy_cstr(a->model, sizeof(a->model), ev->text, ev->len);
            if (ev->id) copy_cstr(a->response_id, sizeof(a->response_id), ev->id, 0xFFFFFFFFu);
            break;
        case SEV_BLOCK_START: {
            if (find_block(a, ev->index)) break;    // duplicate start: keep the first
            if (a->count == STREAM_MAX_BLOCKS || ev->part_kind >= PART_KIND_COUNT) { ++a->dropped; break; }
            StreamBlock* b = &a->blocks[a->count++];
            memset(b, 0, sizeof(*b));
            b->index = ev->index;
            b->kind = ev->part_kind;
            b->flags = ev->flags;
            b->open = true;
            copy_cstr(b->id, sizeof(b->id), ev->id, 0xFFFFFFFFu);
            copy_cstr(b->name, sizeof(b->name), ev->name, 0xFFFFFFFFu);
            break;
        }
        case SEV_DELTA:
            if (StreamBlock* b = find_block(a, ev->index)) append(a, &b->text, ev->text, ev->len);
            break;
        case SEV_OPAQUE:
            if (StreamBlock* b = find_block(a, ev->index)) append(a, &b->opaque, ev->text, ev->len);
            break;
        case SEV_BLOCK_STOP:
            if (StreamBlock* b = find_block(a, ev->index)) b->open = false;
            break;
        case SEV_USAGE:
            if (ev->usage.input) a->usage.input = ev->usage.input;
            if (ev->usage.output) a->usage.output = ev->usage.output;
            if (ev->usage.cache_read) a->usage.cache_read = ev->usage.cache_read;
            if (ev->usage.cache_write) a->usage.cache_write = ev->usage.cache_write;
            if (ev->usage.reasoning) a->usage.reasoning = ev->usage.reasoning;
            break;
        case SEV_STOP:
            a->stop = ev->stop ? ev->stop : STOP_END;
            break;
        case SEV_ERROR:
            a->error = true;
            a->retryable = ev->retryable;
            a->status = ev->status;
            a->stop = STOP_ERROR;
            copy_cstr(a->error_msg, sizeof(a->error_msg), ev->text, ev->text ? ev->len : 0);
            break;
    }
}

u32 accum_commit(const StreamAccum* a, Transcript* t, u8 provider, u32 account) {
    const u32 m = tr_add_msg(t, ROLE_ASSISTANT, provider, account, a->model[0] ? a->model : nullptr);
    if (m == ~0u) return ~0u;
    Msg* msg = &t->msgs.data[m];
    msg->usage = a->usage;
    msg->stop = a->stop;
    for (u32 i = 0; i < a->count; ++i) {
        const StreamBlock* b = &a->blocks[i];
        const u32 text = b->text.count ? tr_str(t, b->text.data, b->text.count) : 0;
        const u32 opaque = b->opaque.count ? tr_str(t, b->opaque.data, b->opaque.count) : 0;
        const u32 id = tr_str(t, b->id), name = tr_str(t, b->name);
        Part* p = tr_add_part(t, m, b->kind);
        if (!p) return ~0u;
        p->provider = provider;
        p->flags = b->flags | (b->open ? PF_PARTIAL : 0);
        p->opaque = opaque;
        p->id = id;
        p->name = name;
        if (b->kind == PART_TOOL_CALL) p->args = text;
        else p->text = text;
    }
    return m;
}
