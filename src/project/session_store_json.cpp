// Session JSONL lines <-> SessionHeader / Transcript messages (session_store.h). Pure: no Win32.
#include "core/json.h"
#include "core/str.h"
#include "llm/ids.h"
#include "project/session_store.h"
#include <string.h>

namespace {
const char* const ROLE_IDS[] = { "user", "assistant" };
const char* const KIND_IDS[PART_KIND_COUNT] = { "text", "thinking", "tool_call", "tool_result", "image", "document", "notice" };
const char* const STOP_IDS[] = { "", "end", "tool_use", "max_tokens", "refusal", "pause", "error", "cancelled" };
}  // namespace

static u8 index_of(const char* const* ids, u32 count, const char* s, u8 missing) {
    for (u32 i = 0; i < count; ++i)
        if (!strcmp(ids[i], s)) return (u8)i;
    return missing;
}

static void key_str(JsonWriter* w, const char* key, const char* s) {
    if (!s || !s[0]) return;
    jw_key(w, key);
    jw_str(w, s);
}

static void key_u64(JsonWriter* w, const char* key, u64 v) {
    if (!v) return;
    jw_key(w, key);
    jw_u64(w, v);
}

void session_write_header(Vec<char>* out, const SessionHeader* h) {
    JsonWriter w;
    jw_init(&w, out);
    jw_obj_begin(&w);
    jw_key(&w, "v");
    jw_u64(&w, 1);
    key_str(&w, "id", h->id);
    key_str(&w, "project", h->project);
    key_str(&w, "title", h->title);
    key_u64(&w, "created", h->created_ms);
    key_u64(&w, "account", h->account);
    key_str(&w, "model", h->model);
    if (h->effort != EFF_DEFAULT) key_str(&w, "effort", effort_id(h->effort));
    key_str(&w, "mode", h->mode);
    if (h->flags & SESSION_PINNED) {
        jw_key(&w, "pinned");
        jw_bool(&w, true);
    }
    if (h->flags & SESSION_ARCHIVED) {
        jw_key(&w, "archived");
        jw_bool(&w, true);
    }
    jw_obj_end(&w);
    buf_append(out, "\n", 1);
}

void session_write_msg(Vec<char>* out, const Transcript* t, u32 msg) {
    if (msg >= t->msgs.count) return;
    const Msg* m = &t->msgs.data[msg];
    JsonWriter w;
    jw_init(&w, out);
    jw_obj_begin(&w);
    key_str(&w, "role", m->role < ARRAY_COUNT(ROLE_IDS) ? ROLE_IDS[m->role] : "user");
    key_str(&w, "provider", provider_id(m->provider));
    key_u64(&w, "account", m->account);
    key_str(&w, "model", tr_s(t, m->model));
    key_u64(&w, "time", m->time_ms);
    if (m->stop < ARRAY_COUNT(STOP_IDS)) key_str(&w, "stop", STOP_IDS[m->stop]);
    if (m->effort < EFF_COUNT) key_str(&w, "effort", effort_id(m->effort));
    const Usage& u = m->usage;
    if (u.input || u.output || u.cache_read || u.cache_write || u.reasoning) {
        jw_key(&w, "usage");
        jw_obj_begin(&w);
        key_u64(&w, "input", u.input);
        key_u64(&w, "output", u.output);
        key_u64(&w, "cache_read", u.cache_read);
        key_u64(&w, "cache_write", u.cache_write);
        key_u64(&w, "reasoning", u.reasoning);
        jw_obj_end(&w);
    }
    jw_key(&w, "parts");
    jw_arr_begin(&w);
    for (u32 i = 0; i < m->part_count && m->first_part + i < t->parts.count; ++i) {
        const Part* p = tr_part(t, msg, i);
        jw_obj_begin(&w);
        key_str(&w, "kind", p->kind < PART_KIND_COUNT ? KIND_IDS[p->kind] : "notice");
        key_u64(&w, "flags", p->flags);
        key_str(&w, "provider", provider_id(p->provider));
        key_str(&w, "text", tr_s(t, p->text));
        key_str(&w, "id", tr_s(t, p->id));
        key_str(&w, "name", tr_s(t, p->name));
        key_str(&w, "args", tr_s(t, p->args));
        key_str(&w, "opaque", tr_s(t, p->opaque));
        key_str(&w, "data", tr_s(t, p->data));
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    buf_append(out, "\n", 1);
}

// ---- reading ----

static const char* get_s(const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    return json_kind(d, n) == JSON_STRING ? json_str(d, n) : "";
}

static u64 get_u64(const JsonDoc* d, u32 obj, const char* key) {
    u64 v = 0;
    const u32 n = json_get(d, obj, key);
    return json_kind(d, n) == JSON_NUMBER && json_u64(d, n, &v) ? v : 0;
}

// String member into the transcript's pool (exact length: strings may hold escaped NULs).
static u32 pool_s(Transcript* t, const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    if (json_kind(d, n) != JSON_STRING) return 0;
    const JsonNode* x = json_node(d, n);
    return x->len ? tr_str(t, d->strs.data + x->str, x->len) : 0;
}

static bool parse_header_doc(JsonDoc* d, const char* line, u32 len, SessionHeader* h) {
    memset(h, 0, sizeof(*h));
    h->effort = EFF_DEFAULT;
    if (!json_parse(d, line, len) || json_kind(d, 0) != JSON_OBJECT || !get_s(d, 0, "id")[0]) return false;
    str_copy(h->id, sizeof(h->id), get_s(d, 0, "id"));
    str_copy(h->project, sizeof(h->project), get_s(d, 0, "project"));
    str_copy(h->title, sizeof(h->title), get_s(d, 0, "title"));
    h->created_ms = get_u64(d, 0, "created");
    const u64 account = get_u64(d, 0, "account");
    h->account = account <= 0xFFFFFFFFu ? (u32)account : 0;
    str_copy(h->model, sizeof(h->model), get_s(d, 0, "model"));
    h->effort = effort_from_id(get_s(d, 0, "effort"));
    str_copy(h->mode, sizeof(h->mode), get_s(d, 0, "mode"));
    bool b = false;
    if (json_bool(d, json_get(d, 0, "pinned"), &b) && b) h->flags |= SESSION_PINNED;
    if (json_bool(d, json_get(d, 0, "archived"), &b) && b) h->flags |= SESSION_ARCHIVED;
    return true;
}

static bool parse_msg_doc(JsonDoc* d, Transcript* t, const char* line, u32 len) {
    if (!json_parse(d, line, len) || json_kind(d, 0) != JSON_OBJECT) return false;
    const u8 role = index_of(ROLE_IDS, ARRAY_COUNT(ROLE_IDS), get_s(d, 0, "role"), 0xFF);
    if (role == 0xFF) return false;
    const u32 parts = json_get(d, 0, "parts");
    if (parts != JSON_NONE && json_kind(d, parts) != JSON_ARRAY) return false;
    const u64 account = get_u64(d, 0, "account");
    const u32 before = t->msgs.count;
    const u32 model = pool_s(t, d, 0, "model");
    const u32 mi = tr_add_msg(t, role, provider_from_id(get_s(d, 0, "provider")), account <= 0xFFFFFFFFu ? (u32)account : 0);
    if (mi == ~0u) return false;
    Msg* m = &t->msgs.data[mi];
    m->model = model;
    m->time_ms = get_u64(d, 0, "time");
    m->stop = index_of(STOP_IDS, ARRAY_COUNT(STOP_IDS), get_s(d, 0, "stop"), STOP_NONE);
    m->effort = effort_from_id(get_s(d, 0, "effort"));     // absent (older files) / unknown → EFF_DEFAULT
    const u32 usage = json_get(d, 0, "usage");
    m->usage.input = get_u64(d, usage, "input");
    m->usage.output = get_u64(d, usage, "output");
    m->usage.cache_read = get_u64(d, usage, "cache_read");
    m->usage.cache_write = get_u64(d, usage, "cache_write");
    m->usage.reasoning = get_u64(d, usage, "reasoning");
    for (u32 n = parts != JSON_NONE ? json_node(d, parts)->first : JSON_NONE; n != JSON_NONE; n = json_node(d, n)->next) {
        if (json_kind(d, n) != JSON_OBJECT) continue;
        const u8 kind = index_of(KIND_IDS, PART_KIND_COUNT, get_s(d, n, "kind"), PART_KIND_COUNT);
        if (kind == PART_KIND_COUNT) continue;       // a part kind from a newer version
        // Strings first: adding to the pool must not happen while holding the Part pointer.
        const u32 text = pool_s(t, d, n, "text"), id = pool_s(t, d, n, "id"), name = pool_s(t, d, n, "name");
        const u32 args = pool_s(t, d, n, "args"), opaque = pool_s(t, d, n, "opaque"), data = pool_s(t, d, n, "data");
        Part* p = tr_add_part(t, mi, kind);
        if (!p) {
            tr_truncate(t, before);
            return false;
        }
        p->flags = (u8)get_u64(d, n, "flags");
        p->provider = provider_from_id(get_s(d, n, "provider"));
        p->text = text;
        p->id = id;
        p->name = name;
        p->args = args;
        p->opaque = opaque;
        p->data = data;
    }
    return true;
}

bool session_parse_header(const char* line, u32 len, SessionHeader* h) {
    JsonDoc d = {};
    const bool ok = parse_header_doc(&d, line, len, h);
    json_free(&d);
    return ok;
}

bool session_parse_msg(Transcript* t, const char* line, u32 len) {
    JsonDoc d = {};
    const bool ok = parse_msg_doc(&d, t, line, len);
    json_free(&d);
    return ok;
}

bool session_parse(const char* text, u64 len, SessionHeader* h, Transcript* t) {
    JsonDoc d = {};
    u64 start = 0;
    bool have_header = false;
    for (u64 i = 0; i <= len; ++i) {
        if (i < len && text[i] != '\n') continue;
        u64 n = i - start;
        const char* line = text + start;
        start = i + 1;
        if (n && line[n - 1] == '\r') --n;
        if (!n || n > SESSION_LINE_MAX) continue;
        if (!have_header) {
            if (!parse_header_doc(&d, line, (u32)n, h)) break;
            have_header = true;
        } else {
            parse_msg_doc(&d, t, line, (u32)n);     // malformed / torn lines are skipped
        }
    }
    json_free(&d);
    return have_header;
}
