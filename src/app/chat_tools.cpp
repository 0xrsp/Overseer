// Tool calls in the chat (app/chat_internal.h): compact rows (status, tool name, one-line argument summary) that
// expand to pretty-printed arguments and the result found by id; the id index over the transcript; expand state.
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/theme.h"
#include "core/json.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <string.h>

// ---- expand state --------------------------------------------------------------------------------------

static Vec<u64> s_open;     // open-addressing set of part keys (0 = empty)

static u64 mix_key(u64 k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdull;
    k ^= k >> 33;
    return k;
}

bool chat_part_open(u64 key) {
    if (!s_open.count || !key) return false;
    for (u32 i = (u32)mix_key(key) & (s_open.count - 1), n = 0; n < s_open.count; i = (i + 1) & (s_open.count - 1), ++n) {
        if (s_open.data[i] == key) return true;
        if (!s_open.data[i]) return false;
    }
    return false;
}

static u32 s_open_used;

static void set_insert(u64 key) {
    if ((s_open_used + 1) * 2 > s_open.count) {     // grow (rehash)
        Vec<u64> old = s_open;
        s_open = {};
        const u32 cap = old.count ? old.count * 2 : 64;
        if (!vec_reserve(&s_open, cap)) { s_open = old; return; }
        s_open.count = cap;
        memset(s_open.data, 0, cap * sizeof(u64));
        s_open_used = 0;
        for (u32 i = 0; i < old.count; ++i)
            if (old.data[i] && old.data[i] != ~0ull) set_insert(old.data[i]);
        vec_free(&old);
    }
    u32 i = (u32)mix_key(key) & (s_open.count - 1);
    while (s_open.data[i] && s_open.data[i] != ~0ull) i = (i + 1) & (s_open.count - 1);
    s_open.data[i] = key;
    ++s_open_used;
}

void chat_part_toggle(u64 key) {
    if (!key) return;
    if (chat_part_open(key)) {      // tombstone
        for (u32 i = (u32)mix_key(key) & (s_open.count - 1);; i = (i + 1) & (s_open.count - 1))
            if (s_open.data[i] == key) { s_open.data[i] = ~0ull; return; }
    }
    set_insert(key);
}

// ---- tool id index -------------------------------------------------------------------------------------

namespace {
struct IdEntry {
    u32 call;       // part index + 1 (0 = none)
    u32 result;
};
}  // namespace

static Vec<IdEntry> s_ids;      // open addressing by id hash
static const Transcript* s_ids_tr;
static u32 s_ids_scanned, s_ids_used, s_ids_gen;

static u64 hash_str(const char* s) {
    u64 h = 0xcbf29ce484222325ull;
    for (; *s; ++s) h = (h ^ (u8)*s) * 0x100000001b3ull;
    return h;
}

static const char* entry_id(const Transcript* t, const IdEntry* e) {
    const u32 p = e->call ? e->call - 1 : e->result - 1;
    return tr_s(t, t->parts.data[p].id);
}

static IdEntry* id_slot(const Transcript* t, const char* id, bool insert) {
    if (!s_ids.count) return nullptr;
    for (u32 i = (u32)hash_str(id) & (s_ids.count - 1), n = 0; n < s_ids.count; i = (i + 1) & (s_ids.count - 1), ++n) {
        IdEntry* e = &s_ids.data[i];
        if (!e->call && !e->result) return insert ? e : nullptr;
        if (!strcmp(entry_id(t, e), id)) return e;
    }
    return nullptr;
}

static void index_part(const Transcript* t, u32 pi);

static void ids_rebuild(const Transcript* t, u32 cap) {
    vec_free(&s_ids);
    if (!vec_reserve(&s_ids, cap)) return;
    s_ids.count = cap;
    memset(s_ids.data, 0, cap * sizeof(IdEntry));
    s_ids_used = 0;
    for (u32 i = 0; i < s_ids_scanned; ++i) index_part(t, i);
}

static void index_part(const Transcript* t, u32 pi) {
    const Part* p = &t->parts.data[pi];
    if ((p->kind != PART_TOOL_CALL && p->kind != PART_TOOL_RESULT) || !p->id) return;
    if ((s_ids_used + 1) * 2 > s_ids.count) {
        const u32 scanned = s_ids_scanned;
        s_ids_scanned = pi;             // rebuild indexes parts before pi, then this one is added below
        ids_rebuild(t, s_ids.count ? s_ids.count * 2 : 256);
        s_ids_scanned = scanned;
        if (!s_ids.count) return;
    }
    IdEntry* e = id_slot(t, tr_s(t, p->id), true);
    if (!e) return;
    if (!e->call && !e->result) ++s_ids_used;
    if (p->kind == PART_TOOL_CALL) e->call = pi + 1;
    else e->result = pi + 1;
}

static void ids_update() {
    const Transcript* t = chat_transcript();
    const u32 gen = chat_state()->gen;
    if (t != s_ids_tr || gen != s_ids_gen || !t || t->parts.count < s_ids_scanned) {
        s_ids_tr = t;
        s_ids_gen = gen;
        s_ids_scanned = 0;
        if (s_ids.count) memset(s_ids.data, 0, s_ids.count * sizeof(IdEntry));
        s_ids_used = 0;
    }
    if (!t) return;
    while (s_ids_scanned < t->parts.count) index_part(t, s_ids_scanned++);
}

static const Part* find_result(const char* id) {
    ids_update();
    const Transcript* t = chat_transcript();
    if (!t || !id || !id[0]) return nullptr;
    const IdEntry* e = id_slot(t, id, false);
    return e && e->result ? &t->parts.data[e->result - 1] : nullptr;
}

bool chat_result_has_call(const char* id) {
    ids_update();
    const Transcript* t = chat_transcript();
    if (!t || !id || !id[0]) return false;
    const IdEntry* e = id_slot(t, id, false);
    return e && e->call;
}

// ---- argument summary / pretty print -------------------------------------------------------------------

namespace {
struct ArgsCache {
    u64 key;
    u32 len;
    u32 last_used;
    char summary[200];
    Vec<char> pretty;
};
}  // namespace

static ArgsCache s_args[48];
static JsonDoc s_json;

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
            for (u32 c = node->first, k = 0; c != JSON_NONE; c = json_node(d, c)->next, ++k) {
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

static void one_line(char* out, u32 cap, const char* s, u32 len) {
    u32 n = 0;
    for (u32 i = 0; i < len && n + 1 < cap; ++i) {
        const char c = s[i];
        if (c == '\n' || c == '\r') {
            if (n + 4 < cap) { memcpy(out + n, " \xE2\x80\xA6", 4); n += 4; }
            break;
        }
        out[n++] = c == '\t' ? ' ' : c;
    }
    while (n > 0 && ((u8)out[n - 1] & 0xC0) == 0x80 && n + 1 >= cap) --n;  // don't end mid-sequence when cut
    out[n] = 0;
}

static const ArgsCache* args_info(const ChatPart* call) {
    const u32 frame = (u32)ImGui::GetFrameCount();
    ArgsCache* slot = nullptr;
    for (ArgsCache& c : s_args)
        if (c.key == call->key && c.len == call->args_len) { c.last_used = frame; return &c; }
    slot = &s_args[0];
    for (ArgsCache& c : s_args)
        if (c.last_used < slot->last_used) slot = &c;
    slot->key = call->key;
    slot->len = call->args_len;
    slot->last_used = frame;
    slot->summary[0] = 0;
    slot->pretty.count = 0;
    if (call->args_len && json_parse(&s_json, call->args, call->args_len) && json_kind(&s_json, 0) == JSON_OBJECT) {
        static const char* const KEYS[] = { "command", "cmd", "pattern", "query", "url", "file_path", "path", "filePath",
                                            "description", "prompt", "name", "text" };
        u32 pick = JSON_NONE;
        for (const char* k : KEYS)
            if ((pick = json_get(&s_json, 0, k)) != JSON_NONE && json_kind(&s_json, pick) == JSON_STRING) break;
        if (pick == JSON_NONE || json_kind(&s_json, pick) != JSON_STRING) {
            pick = JSON_NONE;
            for (u32 c = json_node(&s_json, 0)->first; c != JSON_NONE; c = json_node(&s_json, c)->next)
                if (json_kind(&s_json, c) == JSON_STRING || json_kind(&s_json, c) == JSON_NUMBER) { pick = c; break; }
        }
        if (pick != JSON_NONE) {
            const JsonNode* n = json_node(&s_json, pick);
            one_line(slot->summary, sizeof(slot->summary), s_json.strs.data + n->str, n->len);
        }
        pretty(&s_json, 0, 0, &slot->pretty);
    } else if (call->args_len) {
        one_line(slot->summary, sizeof(slot->summary), call->args, call->args_len);
        vec_append(&slot->pretty, call->args, call->args_len);
    }
    return slot;
}

// ---- rows ----------------------------------------------------------------------------------------------

enum ToolStatus : u8 { TS_PENDING, TS_RUNNING, TS_OK, TS_ERROR };

static constexpr u32 SHOW_BYTES = 16 * 1024;
static constexpr u32 SHOW_LINES = 300;

// Shown part of a long text: up to SHOW_LINES lines / SHOW_BYTES. Returns the length; *hidden = lines left out.
static u32 shown_len(const char* s, u32 len, u32* hidden) {
    u32 lines = 0, i = 0;
    while (i < len && i < SHOW_BYTES && lines < SHOW_LINES) {
        if (s[i] == '\n') ++lines;
        ++i;
    }
    *hidden = 0;
    if (i < len)
        for (u32 k = i; k < len; ++k) *hidden += s[k] == '\n';
    if (i < len && !*hidden) *hidden = 1;
    return i;
}

static u8 guess_lang(const char* s, u32 len) {
    u32 i = 0;
    while (i < len && (s[i] == ' ' || s[i] == '\n')) ++i;
    if (i < len && (s[i] == '{' || s[i] == '[')) return HL_JSON;
    if (len - i >= 4 && (!memcmp(s + i, "--- ", 4) || !memcmp(s + i, "diff", 4) || !memcmp(s + i, "@@ ", 3))) return HL_DIFF;
    return HL_NONE;
}

static void status_icon(ImDrawList* dl, u8 st, ImVec2 c, f32 r) {
    switch (st) {
        case TS_OK: ImGui::RenderCheckMark(dl, ImVec2(c.x - r * 0.8f, c.y - r * 0.8f), col32(g_pal.ok), r * 1.6f); break;
        case TS_ERROR: {
            const ImU32 e = col32(g_pal.error);
            const f32 k = r * 0.7f;
            dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), e, 1.8f);
            dl->AddLine(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y - k), e, 1.8f);
            break;
        }
        case TS_RUNNING: {
            const f32 a = (f32)ImGui::GetTime() * 6.0f;
            dl->PathArcTo(c, r * 0.85f, a, a + 4.2f, 16);
            dl->PathStroke(col32(g_pal.primary), 1.8f);
            app_wake_in(1.0 / 30.0);
            break;
        }
        default: dl->AddCircle(c, r * 0.75f, col32(g_pal.on_surface_variant), 16, 1.4f); break;
    }
}

// Expanded body: labels + code. Returns its height.
static f32 tool_body(const ArgsCache* a, const char* res, u32 res_len, bool has_result, bool error, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const f32 mono = px(cm.size * 0.84f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 dim = col32(g_pal.on_surface_variant);
    f32 y = pos.y;
    if (a->pretty.count) {
        if (!measure) dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x, y), dim, "Input");
        y += cm.small_h;
        u32 hidden = 0;
        const u32 n = shown_len(a->pretty.data, a->pretty.count, &hidden);
        y += md_draw_code(a->pretty.data, n, HL_JSON, mono, ImVec2(pos.x, y), w, measure);
        if (hidden) {
            char more[64];
            snprintf(more, sizeof(more), "\xE2\x80\xA6 %u more lines", hidden);
            if (!measure) dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x, y), dim, more);
            y += cm.small_h;
        }
        y += cm.gap * 0.5f;
    }
    if (!measure) dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x, y), error ? col32(g_pal.error) : dim, !has_result ? "Waiting for the result\xE2\x80\xA6" : error ? "Error" : "Output");
    y += cm.small_h;
    if (has_result) {
        u32 hidden = 0;
        const u32 n = shown_len(res, res_len, &hidden);
        if (!n) {
            if (!measure) dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x, y), dim, "(empty)");
            y += cm.small_h;
        } else {
            y += md_draw_code(res, n, guess_lang(res, n), mono, ImVec2(pos.x, y), w, measure);
        }
        if (hidden) {
            char more[64];
            snprintf(more, sizeof(more), "\xE2\x80\xA6 %u more lines", hidden);
            if (!measure) dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x, y), dim, more);
            y += cm.small_h;
        }
    }
    return y - pos.y;
}

static f32 tool_row(u64 key, const char* name, const ArgsCache* a, u8 st, const char* res, u32 res_len, bool has_result, ImVec2 pos,
                    f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const f32 row_h = px(cm.small_h + cm.pad * 0.7f), pad = px(cm.pad * 0.9f);
    const bool open = chat_part_open(key);
    const bool error = st == TS_ERROR;
    f32 h = row_h;
    if (open) h += tool_body(a, res, res_len, has_result, error, ImVec2(pos.x + pad, pos.y + row_h), w - 2 * pad, true) + pad * 0.8f;
    if (measure) return h;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 bg = error ? theme_mix(g_pal.surface, g_pal.error, theme_is_dark() ? 0.12f : 0.07f) : g_pal.container;
    const ImVec4 border = error ? theme_mix(g_pal.outline_variant, g_pal.error, 0.45f) : g_pal.outline_variant;
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID((void*)(uintptr_t)key);
    const bool clicked = ImGui::InvisibleButton("##tool", ImVec2(w, row_h));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    if (clicked) chat_part_toggle(key);
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const f32 round = px(cm.size * 0.45f);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), col32(bg), round);
    if (hovered) dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + row_h), col32(g_pal.on_surface, 0.04f), round);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), col32(border), round);
    const f32 cy = pos.y + row_h * 0.5f, ir = px(cm.small * 0.45f);
    status_icon(dl, st, ImVec2(pos.x + pad + ir, cy), ir);
    f32 x = pos.x + pad + ir * 2 + px(cm.small * 0.6f);
    const f32 ty = pos.y + px((row_h - cm.small) * 0.5f) - 1;
    const f32 right = pos.x + w - pad - px(cm.small * 1.2f);
    dl->PushClipRect(ImVec2(x, pos.y), ImVec2(right, pos.y + row_h), true);
    dl->AddText(g_fonts.bold, cm.small, ImVec2(x, ty), col32(g_pal.on_surface), name);
    x += text_width(g_fonts.bold, cm.small, name, name + strlen(name)) + px(cm.small * 0.7f);
    if (a && a->summary[0]) {       // summary, ellipsized to the row
        const char* s = a->summary;
        const u32 n = (u32)strlen(s);
        const f32 sw = text_width(g_fonts.mono, cm.small, s, s + n);
        const ImU32 dim = col32(g_pal.on_surface_variant);
        if (x + sw <= right) {
            dl->AddText(g_fonts.mono, cm.small, ImVec2(x, ty), dim, s, s + n);
        } else {
            const f32 ell = text_width(g_fonts.mono, cm.small, "\xE2\x80\xA6", nullptr);
            ImFontBaked* bk = g_fonts.mono->GetFontBaked(cm.small);
            const char* p = s;
            f32 acc = 0.0f;
            while (p < s + n) {
                unsigned c;
                int k = ImTextCharFromUtf8(&c, p, s + n);
                if (k < 1) k = 1;
                const f32 adv = bk->GetCharAdvance((ImWchar)c);
                if (acc + adv > right - x - ell) break;
                acc += adv;
                p += k;
            }
            dl->AddText(g_fonts.mono, cm.small, ImVec2(x, ty), dim, s, p);
            dl->AddText(g_fonts.mono, cm.small, ImVec2(x + acc, ty), dim, "\xE2\x80\xA6");
        }
    }
    dl->PopClipRect();
    ImGui::RenderArrow(dl, ImVec2(pos.x + w - pad - px(cm.small * 0.8f), pos.y + px((row_h - cm.small * 0.9f) * 0.5f)),
                       col32(g_pal.on_surface_variant), open ? ImGuiDir_Down : ImGuiDir_Right, 0.7f);
    if (open) tool_body(a, res, res_len, has_result, error, ImVec2(pos.x + pad, pos.y + row_h), w - 2 * pad, false);
    return h;
}

f32 chat_tool_draw(const ChatPart* call, bool live, ImVec2 pos, f32 width, bool measure) {
    const ArgsCache* a = args_info(call);
    const Part* res = live ? nullptr : find_result(call->id);
    const Transcript* t = chat_transcript();
    u8 st = TS_PENDING;
    if (res) st = (res->flags & PF_ERROR) ? TS_ERROR : TS_OK;
    else if (chat_running()) st = TS_RUNNING;
    const char* text = res ? tr_s(t, res->text) : "";
    const u32 len = (u32)strlen(text);
    return tool_row(call->key, call->name && call->name[0] ? call->name : "tool", a, st, text, len, res != nullptr, pos, width, measure);
}

f32 chat_result_draw(const ChatPart* res, ImVec2 pos, f32 width, bool measure) {
    static ArgsCache empty;
    const u8 st = (res->flags & PF_ERROR) ? TS_ERROR : TS_OK;
    return tool_row(res->key, "Tool result", &empty, st, res->text, res->text_len, true, pos, width, measure);
}
