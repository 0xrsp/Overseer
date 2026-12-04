// Model list filtering, merge with the capability table, cache file format (app/model_catalog_merge.h). Pure.
#include "app/model_catalog_merge.h"
#include "core/json.h"
#include <stdio.h>
#include <string.h>

static bool icontains(const char* s, const char* needle) {
    const size_t n = strlen(needle);
    for (; *s; ++s) {
        size_t i = 0;
        while (i < n && s[i] && (s[i] | 0x20) == (needle[i] | 0x20)) ++i;
        if (i == n) return true;
    }
    return false;
}

bool catalog_id_wanted(u8 provider, const char* id) {
    static const char* const COMMON[] = { "embed", "tts", "whisper", "transcribe", "moderation", "dall-e", "imagen", "veo", "sora", "aqa" };
    static const char* const OPENAI[] = { "davinci", "babbage", "audio", "realtime", "image", "search", "computer-use" };
    static const char* const GOOGLE[] = { "image", "native-audio" };
    if (!id || !id[0]) return false;
    for (const char* w : COMMON)
        if (icontains(id, w)) return false;
    if (provider == PROV_OPENAI)
        for (const char* w : OPENAI)
            if (icontains(id, w)) return false;
    if (provider == PROV_GOOGLE)
        for (const char* w : GOOGLE)
            if (icontains(id, w)) return false;
    return true;
}

static bool digits(const char* s, u32 n) {
    for (u32 i = 0; i < n; ++i)
        if (s[i] < '0' || s[i] > '9') return false;
    return true;
}

// `id` is `base` + "-20261001" / "-2026-10-01" / "@<anything>".
static bool is_snapshot_of(const char* id, const char* base) {
    const size_t n = strlen(base);
    if (!n || strncmp(id, base, n)) return false;
    const char* r = id + n;
    if (r[0] == '@') return r[1] != 0;
    if (r[0] != '-') return false;
    ++r;
    const size_t m = strlen(r);
    if (m == 8 && digits(r, 8)) return true;
    return m == 10 && digits(r, 4) && r[4] == '-' && digits(r + 5, 2) && r[7] == '-' && digits(r + 8, 2);
}

u32 catalog_merge(const CatalogMergeIn* in, ModelCaps* scratch, CatalogEntry* out, u32 cap) {
    constexpr u32 TABLE_MAX = 256;
    bool listed[TABLE_MAX] = {};
    const u32 table_count = in->table_count < TABLE_MAX ? in->table_count : TABLE_MAX;
    const u32 api_count = in->fetched && in->api ? in->api_count : 0;
    for (u32 a = 0; a < api_count; ++a) {
        const ModelCaps* m = model_find(in->provider, in->api[a].id);
        for (u32 t = 0; m && t < table_count; ++t)
            if (in->table[t] == m) listed[t] = true;
    }
    u32 n = 0;
    for (u32 t = 0; t < table_count && n < cap; ++t)
        if (!(in->table[t]->flags & MF_DEPRECATED)) out[n++] = CatalogEntry{ in->table[t], listed[t] };

    u32 synth = 0;
    for (u32 a = 0; a < api_count && n < cap; ++a) {
        const ModelInfo* info = &in->api[a];
        if (!catalog_id_wanted(in->provider, info->id) || model_find(in->provider, info->id)) continue;
        bool skip = false;
        for (u32 b = 0; b < api_count && !skip; ++b) {
            if (b == a) continue;
            const char* other = in->api[b].id;
            if (b < a && !strcmp(other, info->id)) skip = true;     // duplicate
            else if (is_snapshot_of(info->id, other) && catalog_id_wanted(in->provider, other)) skip = true;
        }
        if (skip) continue;
        ModelCaps* s = &scratch[synth++];
        model_caps(in->provider, info->id, s);
        if (info->name[0]) s->name = info->name;
        if (info->context) s->context = info->context;
        if (info->max_output) {
            s->max_output = info->max_output;
            if (s->default_output > s->max_output) s->default_output = s->max_output;
        }
        out[n++] = CatalogEntry{ s, true };
    }

    for (u32 t = 0; t < table_count && n < cap; ++t)
        if ((in->table[t]->flags & MF_DEPRECATED) && (listed[t] || !in->fetched)) out[n++] = CatalogEntry{ in->table[t], listed[t] };
    return n;
}

// ---- cache file ------------------------------------------------------------------------------------------

static void put_field(Vec<char>* out, const char* s) {
    for (; *s; ++s) {
        const char c = (u8)*s < 0x20 ? ' ' : *s;
        buf_append(out, &c, 1);
    }
}

void catalog_cache_write(u32 account, const ModelInfo* rows, u32 count, Vec<char>* out) {
    for (u32 i = 0; i < count; ++i) {
        buf_printf(out, "%u\t", account);
        put_field(out, rows[i].id);
        buf_append(out, "\t", 1);
        put_field(out, rows[i].name);
        buf_printf(out, "\t%u\t%u\n", rows[i].context, rows[i].max_output);
    }
}

static bool parse_u32(const char* s, u32 n, u32* out) {
    if (!n || n > 10 || !digits(s, n)) return false;
    u64 v = 0;
    for (u32 i = 0; i < n; ++i) v = v * 10 + (u32)(s[i] - '0');
    if (v > 0xFFFFFFFFu) return false;
    *out = (u32)v;
    return true;
}

static bool copy_text(char* out, u32 cap, const char* s, u32 n) {
    if (n >= cap) return false;
    for (u32 i = 0; i < n; ++i)
        if ((u8)s[i] < 0x20) return false;
    memcpy(out, s, n);
    out[n] = 0;
    return true;
}

void catalog_cache_parse(const char* text, u32 len, Vec<CatalogCacheRow>* out, u32 max_rows) {
    u32 pos = 0;
    while (pos < len && out->count < max_rows) {
        u32 end = pos;
        while (end < len && text[end] != '\n') ++end;
        u32 line_end = end;
        if (line_end > pos && text[line_end - 1] == '\r') --line_end;
        // Split into exactly five tab-separated fields.
        const char* f[5];
        u32 fl[5], nf = 0, start = pos;
        for (u32 i = pos; i <= line_end && nf < 5; ++i) {
            if (i == line_end || text[i] == '\t') {
                f[nf] = text + start;
                fl[nf++] = i - start;
                start = i + 1;
            }
        }
        CatalogCacheRow r = {};
        const bool ok = nf == 5 && start == line_end + 1 && parse_u32(f[0], fl[0], &r.account) && r.account && fl[1] &&
                        copy_text(r.m.id, sizeof(r.m.id), f[1], fl[1]) && copy_text(r.m.name, sizeof(r.m.name), f[2], fl[2]) &&
                        parse_u32(f[3], fl[3], &r.m.context) && parse_u32(f[4], fl[4], &r.m.max_output);
        if (ok) vec_push(out, r);
        pos = end + 1;
    }
}
