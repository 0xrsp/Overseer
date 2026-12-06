// Pure session UI helpers (app/session_ui_fmt.h).
#include "app/session_ui_fmt.h"
#include "agent/compact.h"
#include "agent/perm.h"
#include "agent/tool.h"
#include "zc/json.h"
#include "llm/models.h"
#include "llm/transcript.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

// ---- time / money --------------------------------------------------------------------------------------

static i64 days_from_civil(i64 y, u32 m, u32 d) {      // days since 1970-01-01 (proleptic Gregorian)
    y -= m <= 2;
    const i64 era = (y >= 0 ? y : y - 399) / 400;
    const u32 yoe = (u32)(y - era * 400);
    const u32 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (i64)doe - 719468;
}

static bool local_tm(u64 ms, struct tm* out) {
    const time_t t = (time_t)(ms / 1000);
    return localtime_s(out, &t) == 0;
}

void sui_relative_time(u64 now_ms, u64 then_ms, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    if (!then_ms) return;
    const u64 d = now_ms > then_ms ? (now_ms - then_ms) / 1000 : 0;
    if (d < 60) { snprintf(out, cap, "just now"); return; }
    if (d < 3600) { snprintf(out, cap, "%u min ago", (u32)(d / 60)); return; }
    struct tm a, b;
    if (!local_tm(now_ms, &a) || !local_tm(then_ms, &b)) { snprintf(out, cap, "%u d ago", (u32)(d / 86400)); return; }
    const i64 days = days_from_civil(a.tm_year + 1900, (u32)a.tm_mon + 1, (u32)a.tm_mday) -
                     days_from_civil(b.tm_year + 1900, (u32)b.tm_mon + 1, (u32)b.tm_mday);
    static const char* const MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    if (days <= 0) snprintf(out, cap, "%u h ago", (u32)(d / 3600));
    else if (days == 1) snprintf(out, cap, "yesterday");
    else if (days < 7) snprintf(out, cap, "%u d ago", (u32)days);
    else if (a.tm_year == b.tm_year) snprintf(out, cap, "%d %s", b.tm_mday, MON[b.tm_mon % 12]);
    else snprintf(out, cap, "%d %s %d", b.tm_mday, MON[b.tm_mon % 12], b.tm_year + 1900);
}

void sui_cost(u64 micro_usd, char* out, u32 cap) {
    if (!cap) return;
    out[0] = 0;
    if (!micro_usd) return;
    if (micro_usd < 10000) { snprintf(out, cap, "<$0.01"); return; }
    if (micro_usd < 1000000000ull) { snprintf(out, cap, "$%.2f", micro_usd / 1e6); return; }
    char digits[24];
    const u32 n = (u32)snprintf(digits, sizeof(digits), "%llu", (unsigned long long)((micro_usd + 500000) / 1000000));
    u32 o = 0;
    if (o + 1 < cap) out[o++] = '$';
    for (u32 i = 0; i < n && o + 1 < cap; ++i) {
        if (i && (n - i) % 3 == 0 && o + 1 < cap) out[o++] = ',';
        if (o + 1 < cap) out[o++] = digits[i];
    }
    out[o] = 0;
}

bool sui_title_matches(const char* title, const char* query) {
    if (!query || !query[0]) return true;
    if (!title) return false;
    auto low = [](char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; };
    for (const char* s = title; *s; ++s) {
        const char* a = s;
        const char* q = query;
        while (*a && *q && low(*a) == low(*q)) { ++a; ++q; }
        if (!*q) return true;
    }
    return false;
}

// ---- labels --------------------------------------------------------------------------------------------

u32 sui_effort_items(u8 mask, u8 out[8]) {
    u32 n = 0;
    for (u8 e = 0; e < EFF_COUNT && n < 8; ++e)
        if (mask & effort_bit(e)) out[n++] = e;
    return n;
}

const char* sui_effort_label(u8 effort) {
    static const char* const NAMES[EFF_COUNT] = { "None", "Minimal", "Low", "Medium", "High", "Extra high", "Max" };
    return effort < EFF_COUNT ? NAMES[effort] : "Default";
}

const char* sui_mode_label(u8 mode) {
    static const char* const NAMES[PERM_MODE_COUNT] = { "Plan", "Ask", "Auto-edit", "Full" };
    return mode < PERM_MODE_COUNT ? NAMES[mode] : "Ask";
}

const char* sui_mode_tip(u8 mode) {
    static const char* const TIPS[PERM_MODE_COUNT] = {
        "Plan: read-only. The agent reads and searches but doesn't edit files or run commands.",
        "Ask: asks before every file edit and command.",
        "Auto-edit: edits files in the project without asking; asks before running commands.",
        "Full: runs everything without asking, except what your ask / deny rules cover.",
    };
    return mode < PERM_MODE_COUNT ? TIPS[mode] : "";
}

const char* sui_provider_label(u8 provider) {
    static const char* const NAMES[PROV_COUNT] = { "", "Anthropic", "OpenAI", "Google", "OpenAI-compatible", "Harness" };
    return provider < PROV_COUNT ? NAMES[provider] : "";
}

// ---- transcript ----------------------------------------------------------------------------------------

bool sui_is_prompt_msg(const Transcript* t, u32 msg) {
    if (!t || msg >= t->msgs.count || t->msgs.data[msg].role != ROLE_USER) return false;
    bool has_prompt = false;
    for (u32 k = 0; k < t->msgs.data[msg].part_count; ++k) {
        const Part* p = tr_part(t, msg, k);
        if (p->kind == PART_NOTICE && !strcmp(tr_s(t, p->id), COMPACT_MARKER_ID)) return false;
        if (p->kind == PART_TEXT && !(p->flags & PF_APP_NOTE) && tr_s(t, p->text)[0]) has_prompt = true;
        if (p->kind == PART_IMAGE || p->kind == PART_DOCUMENT) has_prompt = true;
    }
    return has_prompt;
}

void sui_msg_text(const Transcript* t, u32 msg, Vec<char>* out) {
    if (out->count && out->data[out->count - 1] == 0) --out->count;
    bool first = true;
    if (t && msg < t->msgs.count)
        for (u32 k = 0; k < t->msgs.data[msg].part_count; ++k) {
            const Part* p = tr_part(t, msg, k);
            if (p->kind != PART_TEXT || p->name || (p->flags & PF_APP_NOTE)) continue;     // named: an attached file
            const char* s = tr_s(t, p->text);
            if (!first) vec_append(out, "\n\n", 2);
            vec_append(out, s, (u32)strlen(s));
            first = false;
        }
    vec_push(out, '\0');
}

u32 sui_last_prompt(const Transcript* t) {
    if (!t) return ~0u;
    for (u32 i = t->msgs.count; i-- > 0;)
        if (sui_is_prompt_msg(t, i)) return i;
    return ~0u;
}

static bool writes_files(const char* name) {
    if (const ToolDef* d = tool_find(name)) return (d->flags & TOOL_WRITES) != 0;
    return strstr(name, "write") || strstr(name, "edit");     // unknown (e.g. MCP / harness) tool: guess by name
}

static bool list_has(const Vec<char>* list, const char* s) {
    for (u32 i = 0; i < list->count;) {
        const char* e = list->data + i;
        if (!strcmp(e, s)) return true;
        i += (u32)strlen(e) + 1;
    }
    return false;
}

u32 sui_rewind_files(const Transcript* t, u32 keep, Vec<char>* out) {
    u32 n = 0;
    if (!t) return 0;
    JsonDoc d = {};
    for (u32 m = keep; m < t->msgs.count; ++m) {
        if (t->msgs.data[m].role != ROLE_ASSISTANT) continue;
        for (u32 k = 0; k < t->msgs.data[m].part_count; ++k) {
            const Part* p = tr_part(t, m, k);
            if (p->kind != PART_TOOL_CALL || !writes_files(tr_s(t, p->name))) continue;
            const char* args = tr_s(t, p->args);
            if (!json_parse(&d, args, (u32)strlen(args)) || json_kind(&d, 0) != JSON_OBJECT) continue;
            static const char* const KEYS[] = { "path", "file_path", "filePath" };
            for (const char* key : KEYS) {
                const u32 v = json_get(&d, 0, key);
                if (v == JSON_NONE || json_kind(&d, v) != JSON_STRING) continue;
                const char* path = json_str(&d, v);
                if (path[0] && !list_has(out, path)) {
                    vec_append(out, path, (u32)strlen(path) + 1);
                    ++n;
                }
                break;
            }
        }
    }
    json_free(&d);
    return n;
}

// ---- JSON ----------------------------------------------------------------------------------------------

static void pretty(const JsonDoc* d, u32 n, u32 indent, Vec<char>* o) {
    const JsonNode* node = json_node(d, n);
    if (!node) return;
    auto spaces = [&](u32 k) { for (u32 i = 0; i < k; ++i) vec_push(o, ' '); };
    switch (node->kind) {
        case JSON_OBJECT:
        case JSON_ARRAY: {
            const bool obj = node->kind == JSON_OBJECT;
            if (!node->count) { buf_append(o, obj ? "{}" : "[]", 2); return; }
            vec_push(o, obj ? '{' : '[');
            vec_push(o, '\n');
            for (u32 c = node->first; c != JSON_NONE; c = json_node(d, c)->next) {
                spaces(indent + 2);
                if (obj) {
                    vec_push(o, '"');
                    const char* key = json_key(d, c);
                    json_escape(o, key, (u32)strlen(key));
                    buf_append(o, "\": ", 3);
                }
                pretty(d, c, indent + 2, o);
                if (json_node(d, c)->next != JSON_NONE) vec_push(o, ',');
                vec_push(o, '\n');
            }
            spaces(indent);
            vec_push(o, obj ? '}' : ']');
            return;
        }
        case JSON_STRING:
            vec_push(o, '"');
            json_escape(o, d->strs.data + node->str, node->len);
            vec_push(o, '"');
            return;
        case JSON_NUMBER: buf_append(o, d->strs.data + node->str, node->len); return;
        case JSON_TRUE: buf_append(o, "true", 4); return;
        case JSON_FALSE: buf_append(o, "false", 5); return;
        default: buf_append(o, "null", 4); return;
    }
}

void sui_json_pretty(const char* json, u32 len, Vec<char>* out) {
    JsonDoc d = {};
    if (len && json_parse(&d, json, len)) pretty(&d, 0, 0, out);
    else vec_append(out, json, len);
    json_free(&d);
}
