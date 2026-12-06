// Cross-session full-text search (project/session_search.h).
#include "project/session_search.h"
#include "project/prompt.h"
#include "text/suggest.h"
#include "zc/fileio.h"
#include "zc/str.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

// UTF-8 icon sequences matching app/icons.h so formatted label offsets match chat_find byte-for-byte.
constexpr const char* K_ICON_CHECK    = "\xEE\x9C\xBE";
constexpr const char* K_ICON_TERMINAL = "\xEE\x9D\x96";
constexpr const char* K_ICON_WARNING  = "\xEE\x9E\xBA";
constexpr const char* K_ICON_DOCUMENT = "\xEE\xA2\xA5";
constexpr const char* K_ICON_ATTACH   = "\xEE\x9C\xA3";
constexpr const char* K_ICON_IMAGE    = "\xEE\xA2\xB9";

const char* const ROLE_IDS[] = { "user", "assistant" };
const char* const KIND_IDS[PART_KIND_COUNT] = { "text", "thinking", "tool_call", "tool_result", "image", "document", "notice" };
const char* const STOP_IDS[] = { "", "end", "tool_use", "max_tokens", "refusal", "pause", "error", "cancelled" };

struct SearchPart {
    u8 kind, flags;
    bool open;
    bool has_data;
    const char* text;
    u32 text_len;
    const char* id;
    const char* name;
    const char* args;
    u32 args_len;
    u32 seq;
};

u8 index_of(const char* const* ids, u32 count, const char* s, u8 missing) {
    for (u32 i = 0; i < count; ++i)
        if (!strcmp(ids[i], s)) return (u8)i;
    return missing;
}

const char* get_s(const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    return json_kind(d, n) == JSON_STRING ? json_str(d, n) : "";
}

u64 get_u64(const JsonDoc* d, u32 obj, const char* key) {
    u64 v = 0;
    const u32 n = json_get(d, obj, key);
    return json_kind(d, n) == JSON_NUMBER && json_u64(d, n, &v) ? v : 0;
}

u32 pool_s(Transcript* t, const JsonDoc* d, u32 obj, const char* key) {
    const u32 n = json_get(d, obj, key);
    if (json_kind(d, n) != JSON_STRING) return 0;
    const JsonNode* x = json_node(d, n);
    return x->len ? tr_str(t, d->strs.data + x->str, x->len) : 0;
}

// Replaces string values (> 10 bytes) of object keys "data" and "opaque" with "1" / "" so json_parse
// skips multi-MB base64 attachments and thought signatures during search scans.
const char* maybe_strip_heavy(const char* line, u32 len, Vec<char>* clean, u32* out_len) {
    if (len <= 2048) {
        *out_len = len;
        return line;
    }
    clean->count = 0;
    vec_reserve(clean, len < 65536 ? len : 65536);
    u32 i = 0;
    u8 pending_heavy = 0; // 0 = none, 1 = "data", 2 = "opaque"
    while (i < len) {
        const char c = line[i];
        if (c != '"') {
            if (pending_heavy && c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != ':')
                pending_heavy = 0;
            vec_push(clean, c);
            ++i;
            continue;
        }
        u32 j = i + 1;
        while (j < len) {
            if (line[j] == '\\') { j += 2; continue; }
            if (line[j] == '"') break;
            ++j;
        }
        if (j >= len) {
            vec_append(clean, line + i, len - i);
            break;
        }
        const u32 tok_len = j - i + 1;
        u32 k = j + 1;
        while (k < len && (line[k] == ' ' || line[k] == '\t')) ++k;
        const bool is_key = (k < len && line[k] == ':');
        if (is_key) {
            pending_heavy = 0;
            if (tok_len == 6 && !memcmp(line + i, "\"data\"", 6)) pending_heavy = 1;
            else if (tok_len == 8 && !memcmp(line + i, "\"opaque\"", 8)) pending_heavy = 2;
            vec_append(clean, line + i, tok_len);
        } else if (pending_heavy && tok_len > 10) {
            if (pending_heavy == 1) vec_append(clean, "\"1\"", 3);
            else vec_append(clean, "\"\"", 2);
            pending_heavy = 0;
        } else {
            pending_heavy = 0;
            vec_append(clean, line + i, tok_len);
        }
        i = j + 1;
    }
    *out_len = clean->count;
    return clean->data ? clean->data : "";
}

bool parse_search_msg_doc(JsonDoc* d, Transcript* t, const char* line, u32 len, Vec<char>* clean) {
    u32 clen = 0;
    const char* cline = maybe_strip_heavy(line, len, clean, &clen);
    if (!json_parse(d, cline, clen) || json_kind(d, 0) != JSON_OBJECT) return false;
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
    m->effort = effort_from_id(get_s(d, 0, "effort"));
    const u32 usage = json_get(d, 0, "usage");
    m->usage.output = get_u64(d, usage, "output");
    for (u32 n = parts != JSON_NONE ? json_node(d, parts)->first : JSON_NONE; n != JSON_NONE; n = json_node(d, n)->next) {
        if (json_kind(d, n) != JSON_OBJECT) continue;
        const u8 kind = index_of(KIND_IDS, PART_KIND_COUNT, get_s(d, n, "kind"), PART_KIND_COUNT);
        if (kind == PART_KIND_COUNT) continue;
        const u32 text = pool_s(t, d, n, "text");
        const u32 id = pool_s(t, d, n, "id");
        const u32 name = pool_s(t, d, n, "name");
        const u32 args = pool_s(t, d, n, "args");
        const u32 data = get_s(d, n, "data")[0] ? tr_str(t, "1", 1) : 0;
        Part* p = tr_add_part(t, mi, kind);
        if (!p) {
            tr_truncate(t, before);
            return false;
        }
        p->flags = (u8)get_u64(d, n, "flags");
        p->text = text;
        p->id = id;
        p->name = name;
        p->args = args;
        p->data = data;
    }
    return true;
}

void tr_reset_keep_cap(Transcript* t) {
    t->msgs.count = 0;
    t->parts.count = 0;
    if (t->pool.size > 1) t->pool.size = 1;
}

void one_line(char* out, u32 cap, const char* s, u32 len) {
    u32 n = 0;
    for (u32 i = 0; i < len && n + 1 < cap; ++i) {
        const char c = s[i];
        if (c == '\n' || c == '\r') {
            if (n + 4 < cap) { memcpy(out + n, " \xE2\x80\xA6", 4); n += 4; }
            break;
        }
        out[n++] = c == '\t' ? ' ' : c;
    }
    while (n > 0 && ((u8)out[n - 1] & 0xC0) == 0x80 && n + 1 >= cap) --n;
    out[n] = 0;
}

void extract_arg_summary(JsonDoc* jd, const char* args, u32 args_len, char* out, u32 cap) {
    out[0] = 0;
    if (!args || !args_len) return;
    if (json_parse(jd, args, args_len) && json_kind(jd, 0) == JSON_OBJECT) {
        static const char* const KEYS[] = { "command", "cmd", "pattern", "query", "url", "file_path", "path", "filePath",
                                            "description", "prompt", "name", "text" };
        u32 pick = JSON_NONE;
        for (const char* k : KEYS)
            if ((pick = json_get(jd, 0, k)) != JSON_NONE && json_kind(jd, pick) == JSON_STRING) break;
        if (pick == JSON_NONE || json_kind(jd, pick) != JSON_STRING) {
            pick = JSON_NONE;
            for (u32 c = json_node(jd, 0)->first; c != JSON_NONE; c = json_node(jd, c)->next)
                if (json_kind(jd, c) == JSON_STRING || json_kind(jd, c) == JSON_NUMBER) { pick = c; break; }
        }
        if (pick != JSON_NONE) {
            const JsonNode* n = json_node(jd, pick);
            one_line(out, cap, jd->strs.data + n->str, n->len);
        }
    } else {
        one_line(out, cap, args, args_len);
    }
}

void fmt_attachment_label(const SearchPart* p, char* out, u32 cap) {
    const char* icon = p->kind == PART_IMAGE ? K_ICON_IMAGE : p->kind == PART_DOCUMENT ? K_ICON_DOCUMENT : K_ICON_ATTACH;
    snprintf(out, cap, "%s  %s", icon, p->name && p->name[0] ? p->name : p->text);
}

void fmt_app_note_label(const SearchPart* p, char* label, u32 label_cap) {
    const char* body = p->text;
    const char* end = p->text + p->text_len;
    const char* instr = p->open ? nullptr : prompt_note_rest(p->text);
    const bool ci = p->text_len > 11 && !memcmp(p->text, "[CI update ", 11);
    if (instr) body = instr;
    else if (const char* nl = (const char*)memchr(body, '\n', p->text_len)) body = nl + 1;
    char summary[300] = "";
    u32 jobs = 0;
    bool failed = false;
    for (const char* l = instr ? end : body; l < end;) {
        const char* e = (const char*)memchr(l, '\n', (size_t)(end - l));
        if (!e) e = end;
        if (ci) {
            if (e - l > 14 && !memcmp(l, "Pull request #", 14)) {
                const u32 n = (u32)(e - l) < sizeof(summary) - 1 ? (u32)(e - l) : (u32)sizeof(summary) - 1;
                if (jobs++ == 0) {
                    memcpy(summary, l, n);
                    summary[n] = 0;
                }
                for (const char* c = l; c + 6 <= e && !failed; ++c) failed = !memcmp(c, "failed", 6);
            }
        } else if (e - l > 17 && !memcmp(l, "Background shell ", 17) && jobs++ == 0) {
            const char* cut = e;
            for (const char* c = l; c + 1 < e; ++c)
                if (c[0] == ':' && c[1] == ' ') { cut = c; break; }
            const u32 n = (u32)(cut - l) < sizeof(summary) - 1 ? (u32)(cut - l) : (u32)sizeof(summary) - 1;
            memcpy(summary, l, n);
            summary[n] = 0;
        }
        l = e + 1;
    }
    if (jobs != 1) snprintf(summary, sizeof(summary), ci ? "%u pull requests: CI finished" : "%u background tasks ended", jobs);
    if (instr) snprintf(label, label_cap, "%s  Instructions changed: the agent got the new version", K_ICON_DOCUMENT);
    else snprintf(label, label_cap, "%s  %s", !ci ? K_ICON_TERMINAL : failed ? K_ICON_WARNING : K_ICON_CHECK, summary);
}

bool attached_text_part(const SearchPart* p) { return p->kind == PART_TEXT && p->name && p->name[0]; }
bool app_note_part(const SearchPart* p) { return p->kind == PART_TEXT && (p->flags & PF_APP_NOTE) != 0; }
bool is_thumb_part(const SearchPart* p) { return p->kind == PART_IMAGE && p->has_data; }

u8 classify_run_part(u8 kind, bool empty_text) {
    switch (kind) {
        case PART_TOOL_CALL: return TRC_CALL;
        case PART_TOOL_RESULT:
        case PART_THINKING: return TRC_PASS;
        case PART_TEXT: return empty_text ? TRC_PASS : TRC_BREAK;
        default: return TRC_BREAK;
    }
}

bool footer_shown(u8 stop, const char* model, u64 output) {
    return stop != STOP_TOOL_USE && ((model && model[0]) || output || stop > STOP_TOOL_USE);
}

bool seq_part(const Transcript* t, const StreamAccum* live, u32 seq, SearchPart* out) {
    if (seq < t->parts.count) {
        const Part* p = &t->parts.data[seq];
        *out = {};
        out->kind = p->kind;
        out->flags = p->flags;
        out->has_data = p->data != 0 && tr_s(t, p->data)[0] != 0;
        out->text = tr_s(t, p->text);
        out->text_len = (u32)strlen(out->text);
        out->id = tr_s(t, p->id);
        out->name = tr_s(t, p->name);
        out->args = tr_s(t, p->args);
        out->args_len = (u32)strlen(out->args);
        out->seq = seq;
        return true;
    }
    const u32 b = seq - t->parts.count;
    if (!live || seq == ~0u || b >= live->count || b >= STREAM_MAX_BLOCKS) return false;
    const StreamBlock* sb = &live->blocks[b];
    *out = {};
    out->kind = sb->kind;
    out->flags = sb->flags;
    out->open = sb->open;
    if (sb->kind == PART_TOOL_CALL) {
        out->args = sb->text.data ? sb->text.data : "";
        out->args_len = sb->text.count ? (u32)strlen(out->args) : 0;
        out->text = "";
    } else {
        out->text = sb->text.data ? sb->text.data : "";
        out->text_len = sb->text.count ? (u32)strlen(out->text) : 0;
    }
    out->id = sb->id;
    out->name = sb->name;
    out->seq = seq;
    return true;
}

bool tr_has_call_id(const Transcript* t, const char* id) {
    if (!id || !id[0]) return false;
    for (u32 i = 0; i < t->parts.count; ++i) {
        const Part* p = &t->parts.data[i];
        if (p->kind == PART_TOOL_CALL && p->id && !strcmp(tr_s(t, p->id), id)) return true;
    }
    return false;
}

bool tr_has_finished_result(const Transcript* t, const StreamAccum* live, const char* id) {
    if (!id || !id[0]) return false;
    for (u32 i = t->parts.count; i-- > 0;) {
        const Part* p = &t->parts.data[i];
        if (p->kind == PART_TOOL_RESULT && p->id && !strcmp(tr_s(t, p->id), id))
            return (p->flags & PF_PARTIAL) == 0;
    }
    if (live) {
        for (u32 b = live->count; b-- > 0;) {
            const StreamBlock* sb = &live->blocks[b];
            if (sb->kind == PART_TOOL_RESULT && !strcmp(sb->id, id))
                return !sb->open && (sb->flags & PF_PARTIAL) == 0;
        }
    }
    return false;
}

const ToolRun* find_run(const Vec<ToolRun>* runs, u32 seq) {
    if (seq == ~0u || !runs->count) return nullptr;
    u32 lo = 0, hi = runs->count;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        if (runs->data[mid].first <= seq) lo = mid + 1;
        else hi = mid;
    }
    if (lo && seq <= runs->data[lo - 1].last) return &runs->data[lo - 1];
    return nullptr;
}

struct RunLabelTexts {
    char title[48];
    char running_name[200];
    char summary[320];
    bool running_closed;
};

void build_run_texts(const Transcript* t, const StreamAccum* live, bool session_running,
                     JsonDoc* jd, const ToolRun* r, RunLabelTexts* out) {
    *out = {};
    struct NameCount { const char* name; u32 n; };
    NameCount names[6] = {};
    u32 name_count = 0, extra = 0;
    bool any_running = false;
    SearchPart last_running = {};
    for (u32 seq = r->first; seq <= r->last; ++seq) {
        SearchPart c;
        if (!seq_part(t, live, seq, &c) || c.kind != PART_TOOL_CALL) continue;
        if (session_running && !tr_has_finished_result(t, live, c.id)) {
            any_running = true;
            last_running = c;
        }
        const char* nm = c.name && c.name[0] ? c.name : "tool";
        u32 k = 0;
        while (k < name_count && strcmp(names[k].name, nm)) ++k;
        if (k < name_count) ++names[k].n;
        else if (name_count < ARRAY_COUNT(names)) names[name_count++] = { nm, 1 };
        else ++extra;
    }
    snprintf(out->title, sizeof(out->title), "%u tool calls", r->calls);
    if (any_running) {
        out->running_closed = true;
        const char* full = last_running.name && last_running.name[0] ? last_running.name : "tool";
        one_line(out->running_name, sizeof(out->running_name), full, (u32)strlen(full));
        char arg_sum[200];
        extract_arg_summary(jd, last_running.args, last_running.args_len, arg_sum, sizeof(arg_sum));
        if (arg_sum[0] && strcmp(arg_sum, out->running_name))
            str_copy(out->summary, sizeof(out->summary), arg_sum);
    } else {
        for (u32 k = 0; k < name_count; ++k) {
            char one[96], nm[64];
            one_line(nm, sizeof(nm), names[k].name, (u32)strlen(names[k].name));
            if (names[k].n > 1) snprintf(one, sizeof(one), "%s%s \xC3\x97%u", k ? " \xC2\xB7 " : "", nm, names[k].n);
            else snprintf(one, sizeof(one), "%s%s", k ? " \xC2\xB7 " : "", nm);
            str_append(out->summary, sizeof(out->summary), one);
        }
        if (extra) {
            char more[32];
            snprintf(more, sizeof(more), " \xC2\xB7 +%u", extra);
            str_append(out->summary, sizeof(out->summary), more);
        }
    }
}

struct HitEmitCtx {
    SessionSearchResult* res;
    u32 chat_hits;
    u32 chat_total;
};

void emit_plain_hits(HitEmitCtx* ctx, Vec<ChatMatch>* tmp, const char* text, u32 len,
                     const char* query, u32 qlen, bool case_sens, bool whole_word,
                     u32 msg, u32 part, u8 sub, u32 block, u8 hit_kind,
                     const char* prefix = nullptr, const char* suffix = nullptr) {
    if (!text || !len) return;
    tmp->count = 0;
    chat_search_text(text, len, query, qlen, case_sens, whole_word, msg, part, sub, block, tmp);
    if (!tmp->count) return;
    ctx->chat_total += tmp->count;
    for (u32 i = 0; i < tmp->count; ++i) {
        if (ctx->chat_hits >= SESSION_SEARCH_MAX_PER_CHAT) break;
        if (ctx->res->hits.count >= SESSION_SEARCH_MAX_TOTAL_HITS) {
            ctx->res->truncated = true;
            break;
        }
        SessionHit h = {};
        h.match = tmp->data[i];
        h.kind = hit_kind;
        char body[220];
        u32 hs = 0, he = 0;
        chat_search_snippet(text, len, h.match.start, h.match.end, body, sizeof(body), &hs, &he);
        if (prefix && prefix[0]) {
            const u32 plen = (u32)strlen(prefix);
            if (plen + 8 < sizeof(h.snippet)) {
                snprintf(h.snippet, sizeof(h.snippet), "%s%s", prefix, body);
                const u32 cap_end = (u32)strlen(h.snippet);
                hs = hs + plen <= cap_end ? hs + plen : cap_end;
                he = he + plen <= cap_end ? he + plen : cap_end;
            } else {
                str_copy(h.snippet, sizeof(h.snippet), body);
            }
        } else if (suffix && suffix[0]) {
            snprintf(h.snippet, sizeof(h.snippet), "%s%s", body, suffix);
            const u32 cap_end = (u32)strlen(h.snippet);
            if (hs > cap_end) hs = cap_end;
            if (he > cap_end) he = cap_end;
        } else {
            str_copy(h.snippet, sizeof(h.snippet), body);
        }
        h.hl_start = (u16)hs;
        h.hl_end = (u16)he;
        vec_push(&ctx->res->hits, h);
        ++ctx->chat_hits;
    }
}

void emit_md_hits(HitEmitCtx* ctx, SessionSearchScratch* sc, const char* text, u32 len,
                  const char* query, u32 qlen, bool case_sens, bool whole_word,
                  u32 msg, u32 part, u8 hit_kind) {
    if (!text || !len) return;
    md_parse(&sc->md, text, len);
    sc->tmp.count = 0;
    chat_search_md(&sc->md, query, qlen, case_sens, whole_word, msg, part, &sc->md_buf, &sc->tmp);
    if (!sc->tmp.count) return;
    ctx->chat_total += sc->tmp.count;

    u32 cached_block = MD_NONE;
    const char* btext = nullptr;
    u32 blen = 0;
    for (u32 i = 0; i < sc->tmp.count; ++i) {
        if (ctx->chat_hits >= SESSION_SEARCH_MAX_PER_CHAT) break;
        if (ctx->res->hits.count >= SESSION_SEARCH_MAX_TOTAL_HITS) {
            ctx->res->truncated = true;
            break;
        }
        const ChatMatch& m = sc->tmp.data[i];
        if (m.block != cached_block) {
            cached_block = m.block;
            chat_search_md_block_text(&sc->md, m.block, &sc->md_buf, &btext, &blen);
        }
        SessionHit h = {};
        h.match = m;
        h.kind = hit_kind;
        u32 hs = 0, he = 0;
        chat_search_snippet(btext, blen, m.start, m.end, h.snippet, sizeof(h.snippet), &hs, &he);
        h.hl_start = (u16)hs;
        h.hl_end = (u16)he;
        vec_push(&ctx->res->hits, h);
        ++ctx->chat_hits;
    }
}

bool is_cancelled(const SessionSearchOpts* o) {
    return o->cancel_gen && o->cancel_gen->load(std::memory_order_relaxed) != o->expected_gen;
}

int cmp_group_newest(const void* a, const void* b) {
    const SessionHitGroup* x = (const SessionHitGroup*)a;
    const SessionHitGroup* y = (const SessionHitGroup*)b;
    const u64 tx = x->header.mtime_ms ? x->header.mtime_ms : x->header.created_ms;
    const u64 ty = y->header.mtime_ms ? y->header.mtime_ms : y->header.created_ms;
    if (tx != ty) return tx > ty ? -1 : 1;
    return strcmp(y->header.id, x->header.id);
}

}  // namespace

void session_search_result_clear(SessionSearchResult* r) {
    r->groups.count = 0;
    r->hits.count = 0;
    r->total_matches = 0;
    r->sessions_scanned = 0;
    r->truncated = false;
}

void session_search_result_free(SessionSearchResult* r) {
    vec_free(&r->groups);
    vec_free(&r->hits);
    *r = {};
}

void session_search_scratch_free(SessionSearchScratch* sc) {
    json_free(&sc->json);
    md_free(&sc->md);
    vec_free(&sc->md_buf);
    vec_free(&sc->line_clean);
    tr_free(&sc->tr);
    vec_free(&sc->runs);
    vec_free(&sc->pair_in);
    vec_free(&sc->pair_out);
    vec_free(&sc->tmp);
    *sc = {};
}

void session_open_snap_capture(SessionOpenSnap* dst, const SessionHeader* hdr,
                               const Transcript* tr, const StreamAccum* live, bool running) {
    *dst = {};
    accum_init(&dst->live);
    if (hdr) dst->header = *hdr;
    dst->running = running;

    u64 max_t = dst->header.mtime_ms ? dst->header.mtime_ms : dst->header.created_ms;
    if (tr) {
        for (u32 mi = 0; mi < tr->msgs.count; ++mi) {
            const Msg* src_m = &tr->msgs.data[mi];
            if (src_m->time_ms > max_t) max_t = src_m->time_ms;
            const u32 dmi = tr_add_msg(&dst->tr, src_m->role, src_m->provider, src_m->account, tr_s(tr, src_m->model));
            if (dmi == ~0u) break;
            Msg* dm = &dst->tr.msgs.data[dmi];
            dm->stop = src_m->stop;
            dm->effort = src_m->effort;
            dm->time_ms = src_m->time_ms;
            dm->usage = src_m->usage;
            for (u32 pi = 0; pi < src_m->part_count && src_m->first_part + pi < tr->parts.count; ++pi) {
                const Part* sp = tr_part(tr, mi, pi);
                const u32 text = sp->text ? tr_str(&dst->tr, tr_s(tr, sp->text)) : 0;
                const u32 id = sp->id ? tr_str(&dst->tr, tr_s(tr, sp->id)) : 0;
                const u32 name = sp->name ? tr_str(&dst->tr, tr_s(tr, sp->name)) : 0;
                const u32 args = sp->args ? tr_str(&dst->tr, tr_s(tr, sp->args)) : 0;
                const u32 data = (sp->data && tr_s(tr, sp->data)[0]) ? tr_str(&dst->tr, "1", 1) : 0;
                Part* dp = tr_add_part(&dst->tr, dmi, sp->kind);
                if (!dp) break;
                dp->flags = sp->flags;
                dp->provider = sp->provider;
                dp->text = text;
                dp->id = id;
                dp->name = name;
                dp->args = args;
                dp->data = data;
            }
        }
    }
    dst->header.mtime_ms = max_t;

    if (live && (live->count > 0 || (live->error && live->error_msg[0]))) {
        dst->has_live = true;
        dst->live.count = live->count <= STREAM_MAX_BLOCKS ? live->count : STREAM_MAX_BLOCKS;
        dst->live.usage = live->usage;
        dst->live.stop = live->stop;
        dst->live.started = live->started;
        dst->live.error = live->error;
        str_copy(dst->live.model, sizeof(dst->live.model), live->model);
        str_copy(dst->live.error_msg, sizeof(dst->live.error_msg), live->error_msg);
        for (u32 b = 0; b < dst->live.count; ++b) {
            const StreamBlock* sb = &live->blocks[b];
            StreamBlock* db = &dst->live.blocks[b];
            db->index = sb->index;
            db->kind = sb->kind;
            db->flags = sb->flags;
            db->open = sb->open;
            str_copy(db->id, sizeof(db->id), sb->id);
            str_copy(db->name, sizeof(db->name), sb->name);
            if (sb->text.count && sb->text.data) {
                const u32 slen = (u32)strlen(sb->text.data);
                if (slen) {
                    vec_append(&db->text, sb->text.data, slen);
                    vec_push(&db->text, '\0');
                }
            }
        }
    }
}

void session_open_snap_free(SessionOpenSnap* s) {
    tr_free(&s->tr);
    accum_free(&s->live);
    *s = {};
}

bool session_parse_search_jsonl(const char* text, u64 len, SessionHeader* h, Transcript* t, SessionSearchScratch* sc) {
    tr_reset_keep_cap(t);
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
            if (!session_parse_header(line, (u32)n, h)) break;
            have_header = true;
        } else {
            parse_search_msg_doc(&sc->json, t, line, (u32)n, &sc->line_clean);
        }
    }
    return have_header;
}

void session_search_transcript(const SessionHeader* hdr, const char* project_name,
                               const Transcript* tr, const StreamAccum* live, bool running,
                               const char* query, u32 qlen, bool case_sensitive, bool whole_word,
                               SessionSearchScratch* sc, SessionSearchResult* out) {
    if (!hdr || !query || !qlen || !sc || !out) return;

    // Check session title first.
    bool title_matched = false;
    u16 title_hs = 0, title_he = 0;
    if (hdr->title[0]) {
        sc->tmp.count = 0;
        const u32 tlen = (u32)strlen(hdr->title);
        chat_search_text(hdr->title, tlen, query, qlen, case_sensitive, whole_word, 0, 0, 0, 0, &sc->tmp);
        if (sc->tmp.count) {
            title_matched = true;
            title_hs = (u16)sc->tmp.data[0].start;
            title_he = (u16)sc->tmp.data[0].end;
        }
    }

    const u32 first_hit = out->hits.count;
    HitEmitCtx ctx = { out, 0, 0 };

    if (tr && (tr->msgs.count > 0 || (live && (live->count > 0 || (live->error && live->error_msg[0]))))) {
        // Pre-scan tool runs across transcript + live stream so group headers match chat_runs.cpp.
        sc->runs.count = 0;
        ToolRunScan rscan = {};
        for (u32 mi = 0; mi < tr->msgs.count; ++mi) {
            const Msg* m = &tr->msgs.data[mi];
            for (u32 k = 0; k < m->part_count && m->first_part + k < tr->parts.count; ++k) {
                const u32 g = m->first_part + k;
                const Part* p = &tr->parts.data[g];
                tool_runs_add(&rscan, g, classify_run_part(p->kind, !tr_s(tr, p->text)[0]), &sc->runs);
            }
            if (m->role == ROLE_ASSISTANT && footer_shown(m->stop, tr_s(tr, m->model), m->usage.output))
                tool_runs_add(&rscan, ~0u, TRC_BREAK, &sc->runs);
        }
        const u32 live_base = tr->parts.count;
        if (live) {
            for (u32 b = 0; b < live->count && b < STREAM_MAX_BLOCKS; ++b) {
                const StreamBlock* sb = &live->blocks[b];
                const bool empty = sb->kind != PART_TOOL_CALL && !(sb->text.count && sb->text.data && sb->text.data[0]);
                tool_runs_add(&rscan, live_base + b, classify_run_part(sb->kind, empty), &sc->runs);
            }
        }
        tool_runs_close(&rscan, &sc->runs);

        // Pre-test static labels once per session.
        sc->tmp.count = 0;
        chat_search_text("Tool result", 11, query, qlen, case_sensitive, whole_word, 0, 0, 0, 0, &sc->tmp);
        const bool hits_tool_result = sc->tmp.count > 0;
        sc->tmp.count = 0;
        chat_search_text("Thinking", 8, query, qlen, case_sensitive, whole_word, 0, 0, 0, 0, &sc->tmp);
        const bool hits_thinking = sc->tmp.count > 0;
        sc->tmp.count = 0;
        chat_search_text("Thinking (redacted)", 19, query, qlen, case_sensitive, whole_word, 0, 0, 0, 0, &sc->tmp);
        const bool hits_thinking_red = sc->tmp.count > 0;

        Vec<SearchPart> mparts = {};
        auto search_msg = [&](u32 msg_idx, u8 role, bool is_live, const SearchPart* parts, u32 part_count) {
            if (role == ROLE_USER) {
                for (u32 i = 0; i < part_count; ++i) {
                    const SearchPart* p = &parts[i];
                    if (p->kind != PART_TEXT || attached_text_part(p) || app_note_part(p)) continue;
                    if (p->text_len)
                        emit_md_hits(&ctx, sc, p->text, p->text_len, query, qlen, case_sensitive, whole_word,
                                     msg_idx, i, SHIT_USER);
                }
                for (u32 i = 0; i < part_count; ++i) {
                    const SearchPart* p = &parts[i];
                    const u32 slot = part_count + i;
                    if (is_thumb_part(p)) {
                        while (i + 1 < part_count && is_thumb_part(&parts[i + 1])) ++i;
                    } else if (p->kind == PART_IMAGE || p->kind == PART_DOCUMENT || attached_text_part(p)) {
                        char label[200];
                        fmt_attachment_label(p, label, sizeof(label));
                        emit_plain_hits(&ctx, &sc->tmp, label, (u32)strlen(label), query, qlen, case_sensitive, whole_word,
                                        msg_idx, slot, CHAT_SUB_ATTACHMENT, 0, SHIT_ATTACHMENT);
                    } else if (p->kind == PART_NOTICE) {
                        emit_plain_hits(&ctx, &sc->tmp, p->text, p->text_len, query, qlen, case_sensitive, whole_word,
                                        msg_idx, slot, CHAT_SUB_MAIN, 0, SHIT_NOTICE);
                    } else if (app_note_part(p)) {
                        char label[340];
                        fmt_app_note_label(p, label, sizeof(label));
                        emit_plain_hits(&ctx, &sc->tmp, label, (u32)strlen(label), query, qlen, case_sensitive, whole_word,
                                        msg_idx, slot, CHAT_SUB_HEAD, 0, SHIT_NOTICE);
                    } else if (p->kind == PART_TOOL_RESULT && hits_tool_result && !tr_has_call_id(tr, p->id)) {
                        if (!find_run(&sc->runs, p->seq))
                            emit_plain_hits(&ctx, &sc->tmp, "Tool result", 11, query, qlen, case_sensitive, whole_word,
                                            msg_idx, slot, CHAT_SUB_HEAD, 0, SHIT_TOOL);
                    }
                }
                return;
            }

            // Assistant message: pair intra-message tool calls & results.
            sc->pair_in.count = 0;
            sc->pair_out.count = 0;
            vec_reserve(&sc->pair_in, part_count);
            vec_reserve(&sc->pair_out, part_count);
            for (u32 i = 0; i < part_count; ++i) {
                ToolPairPart tp = { parts[i].kind, parts[i].id };
                vec_push(&sc->pair_in, tp);
            }
            if (part_count) {
                sc->pair_out.count = part_count;
                tool_pair(sc->pair_in.data, part_count, sc->pair_out.data);
            }

            for (u32 i = 0; i < part_count; ++i) {
                const SearchPart* p = &parts[i];
                if (const ToolRun* run = find_run(&sc->runs, p->seq)) {
                    if (p->seq == run->first) {
                        RunLabelTexts rt;
                        build_run_texts(tr, live, running, &sc->json, run, &rt);
                        char run_sfx[160] = "";
                        if (rt.summary[0]) snprintf(run_sfx, sizeof(run_sfx), "  %s", rt.summary);
                        emit_plain_hits(&ctx, &sc->tmp, rt.title, (u32)strlen(rt.title), query, qlen, case_sensitive, whole_word,
                                        msg_idx, i, CHAT_SUB_RUN_TITLE, 0, SHIT_TOOL, nullptr, run_sfx);
                        if (rt.running_closed) {
                            emit_plain_hits(&ctx, &sc->tmp, rt.running_name, (u32)strlen(rt.running_name), query, qlen,
                                            case_sensitive, whole_word, msg_idx, i, CHAT_SUB_RUN_SUMMARY, 0, SHIT_TOOL);
                            if (rt.summary[0])
                                emit_plain_hits(&ctx, &sc->tmp, rt.summary, (u32)strlen(rt.summary), query, qlen,
                                                case_sensitive, whole_word, msg_idx, i, CHAT_SUB_RUN_SUMMARY, 1, SHIT_TOOL);
                        } else if (rt.summary[0]) {
                            char run_pfx[64];
                            snprintf(run_pfx, sizeof(run_pfx), "%s: ", rt.title);
                            emit_plain_hits(&ctx, &sc->tmp, rt.summary, (u32)strlen(rt.summary), query, qlen,
                                            case_sensitive, whole_word, msg_idx, i, CHAT_SUB_RUN_SUMMARY, 0, SHIT_TOOL, run_pfx);
                        }
                    }
                    // Also index tool call names + one-line argument summaries inside runs: chat_find_open_at
                    // unfolds the containing run automatically when jumping to a match inside it.
                    if (p->kind != PART_TOOL_CALL) continue;
                }

                switch (p->kind) {
                    case PART_TEXT: {
                        const u32 vis_len = suggest_visible_len(p->text, p->text_len, is_live && p->open);
                        if (vis_len)
                            emit_md_hits(&ctx, sc, p->text, vis_len, query, qlen, case_sensitive, whole_word,
                                         msg_idx, i, SHIT_ASSISTANT);
                        break;
                    }
                    case PART_THINKING: {
                        const bool redacted = (p->flags & PF_REDACTED) != 0;
                        if (redacted ? hits_thinking_red : hits_thinking) {
                            const char* head = redacted ? "Thinking (redacted)" : "Thinking";
                            emit_plain_hits(&ctx, &sc->tmp, head, (u32)strlen(head), query, qlen, case_sensitive, whole_word,
                                            msg_idx, i, CHAT_SUB_HEAD, 0, SHIT_ASSISTANT);
                        }
                        break;
                    }
                    case PART_TOOL_CALL: {
                        char title[200], summary[200];
                        const char* raw_name = p->name && p->name[0] ? p->name : "tool";
                        one_line(title, sizeof(title), raw_name, (u32)strlen(raw_name));
                        extract_arg_summary(&sc->json, p->args, p->args_len, summary, sizeof(summary));
                        const bool has_sum = summary[0] && strcmp(summary, title) != 0;
                        char sfx[210] = "";
                        if (has_sum) snprintf(sfx, sizeof(sfx), ": %s", summary);
                        emit_plain_hits(&ctx, &sc->tmp, title, (u32)strlen(title), query, qlen, case_sensitive, whole_word,
                                        msg_idx, i, CHAT_SUB_HEAD, 0, SHIT_TOOL, nullptr, sfx);
                        if (has_sum) {
                            char pfx[210];
                            snprintf(pfx, sizeof(pfx), "%s: ", title);
                            emit_plain_hits(&ctx, &sc->tmp, summary, (u32)strlen(summary), query, qlen, case_sensitive, whole_word,
                                            msg_idx, i, CHAT_SUB_SUMMARY, 0, SHIT_TOOL, pfx);
                        }
                        break;
                    }
                    case PART_TOOL_RESULT:
                        if (hits_tool_result && sc->pair_out.data[i] == ~0u && !tr_has_call_id(tr, p->id))
                            emit_plain_hits(&ctx, &sc->tmp, "Tool result", 11, query, qlen, case_sensitive, whole_word,
                                            msg_idx, i, CHAT_SUB_HEAD, 0, SHIT_TOOL);
                        break;
                    case PART_NOTICE:
                        emit_plain_hits(&ctx, &sc->tmp, p->text, p->text_len, query, qlen, case_sensitive, whole_word,
                                        msg_idx, i, CHAT_SUB_MAIN, 0, SHIT_NOTICE);
                        break;
                    case PART_IMAGE:
                        if (is_thumb_part(p)) {
                            while (i + 1 < part_count && is_thumb_part(&parts[i + 1])) ++i;
                        } else {
                            char label[200];
                            fmt_attachment_label(p, label, sizeof(label));
                            emit_plain_hits(&ctx, &sc->tmp, label, (u32)strlen(label), query, qlen, case_sensitive, whole_word,
                                            msg_idx, i, CHAT_SUB_ATTACHMENT, 0, SHIT_ATTACHMENT);
                        }
                        break;
                    case PART_DOCUMENT: {
                        char label[200];
                        fmt_attachment_label(p, label, sizeof(label));
                        emit_plain_hits(&ctx, &sc->tmp, label, (u32)strlen(label), query, qlen, case_sensitive, whole_word,
                                        msg_idx, i, CHAT_SUB_ATTACHMENT, 0, SHIT_ATTACHMENT);
                        break;
                    }
                    default: break;
                }
            }
        };

        for (u32 mi = 0; mi < tr->msgs.count; ++mi) {
            const Msg* m = &tr->msgs.data[mi];
            mparts.count = 0;
            vec_reserve(&mparts, m->part_count);
            for (u32 k = 0; k < m->part_count && m->first_part + k < tr->parts.count; ++k) {
                SearchPart sp;
                if (seq_part(tr, live, m->first_part + k, &sp)) vec_push(&mparts, sp);
            }
            search_msg(mi, m->role, false, mparts.data, mparts.count);
        }
        if (live && (live->count > 0 || (live->error && live->error_msg[0]))) {
            mparts.count = 0;
            vec_reserve(&mparts, live->count + 1);
            for (u32 b = 0; b < live->count && b < STREAM_MAX_BLOCKS; ++b) {
                SearchPart sp;
                if (seq_part(tr, live, live_base + b, &sp)) vec_push(&mparts, sp);
            }
            if (live->error && live->error_msg[0]) {
                SearchPart ep = {};
                ep.kind = PART_NOTICE;
                ep.flags = PF_ERROR;
                ep.text = live->error_msg;
                ep.text_len = (u32)strlen(live->error_msg);
                ep.seq = ~0u;
                vec_push(&mparts, ep);
            }
            search_msg(CHAT_MATCH_LIVE, ROLE_ASSISTANT, true, mparts.data, mparts.count);
        }
        vec_free(&mparts);
    }

    if (!ctx.chat_total && !title_matched) return;

    SessionHitGroup g = {};
    g.header = *hdr;
    str_copy(g.project_name, sizeof(g.project_name), project_name ? project_name : hdr->project);
    g.first_hit = first_hit;
    g.hit_count = ctx.chat_hits;
    g.total_matches = ctx.chat_total;
    g.title_matched = title_matched;
    g.title_hl_start = title_hs;
    g.title_hl_end = title_he;
    vec_push(&out->groups, g);
    out->total_matches += ctx.chat_total ? ctx.chat_total : 1u;
}

bool session_search_all(const SessionSearchOpts* opts, SessionSearchScratch* sc, SessionSearchResult* out) {
    session_search_result_clear(out);
    if (!opts || !opts->query || !opts->query_len || !sc) return true;

    Vec<u8> used_snap = {};
    if (opts->open_snap_count) {
        vec_reserve(&used_snap, opts->open_snap_count);
        used_snap.count = opts->open_snap_count;
        memset(used_snap.data, 0, used_snap.count);
    }

    Vec<SessionHeader> disk_list = {};
    for (u32 pi = 0; pi < opts->project_count; ++pi) {
        if (is_cancelled(opts)) {
            vec_free(&disk_list);
            vec_free(&used_snap);
            return false;
        }
        const SessionProjectDesc* prj = &opts->projects[pi];
        disk_list.count = 0;
        session_list(prj->id, &disk_list);

        for (u32 si = 0; si < disk_list.count; ++si) {
            if (is_cancelled(opts)) {
                vec_free(&disk_list);
                vec_free(&used_snap);
                return false;
            }
            const SessionHeader* dh = &disk_list.data[si];

            // Prefer live in-memory snapshot when this session is currently open.
            const SessionOpenSnap* snap = nullptr;
            for (u32 k = 0; k < opts->open_snap_count; ++k) {
                if (!strcmp(opts->open_snaps[k].header.project, prj->id) &&
                    !strcmp(opts->open_snaps[k].header.id, dh->id)) {
                    snap = &opts->open_snaps[k];
                    used_snap.data[k] = 1;
                    break;
                }
            }

            if (snap) {
                SessionHeader merged = snap->header;
                if (dh->mtime_ms > merged.mtime_ms) merged.mtime_ms = dh->mtime_ms;
                if (!opts->include_archived && (merged.flags & SESSION_ARCHIVED)) continue;
                if (!merged.title[0] && !snap->tr.msgs.count && !snap->has_live) continue;
                ++out->sessions_scanned;
                session_search_transcript(&merged, prj->name, &snap->tr, snap->has_live ? &snap->live : nullptr,
                                          snap->running, opts->query, opts->query_len,
                                          opts->case_sensitive, opts->whole_word, sc, out);
                continue;
            }

            if (!opts->include_archived && (dh->flags & SESSION_ARCHIVED)) continue;

            char path[PATH_CAP];
            if (!session_path(prj->id, dh->id, path, sizeof(path))) continue;
            u32 flen = 0;
            char* ftext = file_read_all(path, SESSION_FILE_MAX, &flen);
            if (!ftext) continue;
            SessionHeader fh = {};
            const bool parsed = session_parse_search_jsonl(ftext, flen, &fh, &sc->tr, sc);
            free(ftext);
            if (!parsed) continue;
            str_copy(fh.id, sizeof(fh.id), dh->id);
            str_copy(fh.project, sizeof(fh.project), prj->id);
            fh.mtime_ms = dh->mtime_ms;
            if (!opts->include_archived && (fh.flags & SESSION_ARCHIVED)) continue;
            if (!fh.title[0] && !sc->tr.msgs.count) continue;
            ++out->sessions_scanned;
            session_search_transcript(&fh, prj->name, &sc->tr, nullptr, false,
                                      opts->query, opts->query_len, opts->case_sensitive, opts->whole_word, sc, out);
        }

        // Any open session in this project that wasn't on disk yet.
        for (u32 k = 0; k < opts->open_snap_count; ++k) {
            if (used_snap.data[k] || strcmp(opts->open_snaps[k].header.project, prj->id) != 0) continue;
            used_snap.data[k] = 1;
            const SessionOpenSnap* snap = &opts->open_snaps[k];
            if (!opts->include_archived && (snap->header.flags & SESSION_ARCHIVED)) continue;
            if (!snap->header.title[0] && !snap->tr.msgs.count && !snap->has_live) continue;
            ++out->sessions_scanned;
            session_search_transcript(&snap->header, prj->name, &snap->tr, snap->has_live ? &snap->live : nullptr,
                                      snap->running, opts->query, opts->query_len,
                                      opts->case_sensitive, opts->whole_word, sc, out);
        }
    }

    vec_free(&disk_list);
    vec_free(&used_snap);
    if (out->groups.count > 1)
        qsort(out->groups.data, out->groups.count, sizeof(SessionHitGroup), cmp_group_newest);
    return !is_cancelled(opts);
}
