#include "llm/transcript.h"
#include <string.h>
#include <time.h>

void tr_free(Transcript* t) {
    vec_free(&t->msgs);
    vec_free(&t->parts);
    strpool_free(&t->pool);
}

u32 tr_str(Transcript* t, const char* s, u32 len) {
    if (!t->pool.max_len) t->pool.max_len = 0xFFFFFFEFu;     // strlen'd strings are kept whole (zc default: 16 MiB)
    return strpool_add(&t->pool, s, len);
}

u64 tr_now_ms() {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (u64)ts.tv_sec * 1000 + (u64)(ts.tv_nsec / 1000000);
}

u32 tr_add_msg(Transcript* t, u8 role, u8 provider, u32 account, const char* model) {
    Msg* m = vec_push(&t->msgs);
    if (!m) return ~0u;
    m->role = role;
    m->provider = provider;
    m->effort = EFF_DEFAULT;
    m->account = account;
    m->model = model ? tr_str(t, model) : 0;
    m->first_part = t->parts.count;
    m->time_ms = tr_now_ms();
    return t->msgs.count - 1;
}

Part* tr_add_part(Transcript* t, u32 msg, u8 kind) {
    if (msg + 1 != t->msgs.count || kind >= PART_KIND_COUNT) return nullptr;
    Part* p = vec_push(&t->parts);
    if (!p) return nullptr;
    p->kind = kind;
    ++t->msgs.data[msg].part_count;
    return p;
}

bool tr_add_text(Transcript* t, u32 msg, const char* text, u32 len) {
    const u32 s = tr_str(t, text, len);
    Part* p = tr_add_part(t, msg, PART_TEXT);
    if (!p) return false;
    p->text = s;
    return true;
}

bool tr_add_tool_call(Transcript* t, u32 msg, const char* id, const char* name, const char* args, u32 args_len) {
    const u32 i = tr_str(t, id), n = tr_str(t, name), a = tr_str(t, args, args_len);
    Part* p = tr_add_part(t, msg, PART_TOOL_CALL);
    if (!p) return false;
    p->id = i;
    p->name = n;
    p->args = a;
    return true;
}

bool tr_add_tool_result(Transcript* t, u32 msg, const char* id, const char* text, u32 len, bool is_error) {
    const u32 i = tr_str(t, id), s = tr_str(t, text, len);
    Part* p = tr_add_part(t, msg, PART_TOOL_RESULT);
    if (!p) return false;
    p->id = i;
    p->text = s;
    if (is_error) p->flags |= PF_ERROR;
    return true;
}

bool tr_add_notice(Transcript* t, u32 msg, const char* text) {
    const u32 s = tr_str(t, text);
    Part* p = tr_add_part(t, msg, PART_NOTICE);
    if (!p) return false;
    p->text = s;
    return true;
}

void tr_truncate(Transcript* t, u32 msg_count) {
    if (msg_count >= t->msgs.count) return;
    t->parts.count = msg_count ? t->msgs.data[msg_count - 1].first_part + t->msgs.data[msg_count - 1].part_count : 0;
    t->msgs.count = msg_count;
}

// ---- ids.h -----------------------------------------------------------------------------------------------

static const char* const s_provider_ids[PROV_COUNT] = { "", "anthropic", "openai", "google", "compat", "harness" };
static const char* const s_effort_ids[EFF_COUNT] = { "none", "minimal", "low", "medium", "high", "xhigh", "max" };

const char* provider_id(u8 p) { return p < PROV_COUNT ? s_provider_ids[p] : ""; }

u8 provider_from_id(const char* id) {
    for (u8 i = 1; i < PROV_COUNT; ++i)
        if (id && !strcmp(id, s_provider_ids[i])) return i;
    return PROV_NONE;
}

const char* effort_id(u8 e) { return e < EFF_COUNT ? s_effort_ids[e] : "default"; }

u8 effort_from_id(const char* id) {
    for (u8 i = 0; i < EFF_COUNT; ++i)
        if (id && !strcmp(id, s_effort_ids[i])) return i;
    return EFF_DEFAULT;
}
