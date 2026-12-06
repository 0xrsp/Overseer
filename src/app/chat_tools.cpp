// Tool calls in the chat (app/chat_internal.h): compact rows (status, tool name, one-line argument summary) that
// expand to pretty-printed arguments and the result found by id; the id index over the transcript; expand state.
#include "app/app.h"
#include "app/chat_find.h"
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/session_ui_fmt.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/ui_widgets.h"
#include "zc/json.h"
#include "zc/str.h"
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
static u32 s_open_gen;

u32 chat_open_gen() { return s_open_gen; }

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
    ++s_open_gen;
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
        sui_json_pretty(call->args, call->args_len, &slot->pretty);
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
        case TS_OK: ui_icon(dl, c, ICON_CHECK, px(r * 2.0f), col32(g_pal.ok)); break;
        case TS_ERROR: {
            ui_icon(dl, c, ICON_CLOSE, px(r * 1.7f), col32(g_pal.error));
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
        chat_find_set_sub(CHAT_SUB_TOOL_INPUT);
        y += md_draw_code(a->pretty.data, n, HL_JSON, mono, ImVec2(pos.x, y), w, measure);
        if (hidden) {
            char more[64];
            snprintf(more, sizeof(more), "\xE2\x80\xA6 %u more lines", hidden);
            if (!measure) dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x, y), dim, more);
            y += cm.small_h;
        }
        y += px(cm.gap * 0.5f);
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
            chat_find_set_sub(CHAT_SUB_TOOL_OUTPUT);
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

// Text ellipsized to end before max_x.
static void draw_clipped(ImDrawList* dl, ImFont* font, f32 size, ImVec2 at, f32 max_x, f32 row_y, f32 row_h, ImU32 col, const char* s) {
    const u32 n = (u32)strlen(s);
    chat_find_line(dl, font, size, at, max_x, row_y, row_h, s, n);
    if (at.x + text_width(font, size, s, s + n) <= max_x) {
        dl->AddText(font, size, at, col, s, s + n);
        return;
    }
    const f32 ell = text_width(font, size, "\xE2\x80\xA6", nullptr);
    ImFontBaked* bk = font->GetFontBaked(size);
    const char* p = s;
    f32 acc = 0.0f;
    while (p < s + n) {
        unsigned c;
        int k = ImTextCharFromUtf8(&c, p, s + n);
        if (k < 1) k = 1;
        const f32 adv = bk->GetCharAdvance((ImWchar)c);
        if (acc + adv > max_x - at.x - ell) break;
        acc += adv;
        p += k;
    }
    dl->AddText(font, size, at, col, s, p);
    dl->AddText(font, size, ImVec2(at.x + acc, at.y), col, "\xE2\x80\xA6");
}

static f32 tool_row(u64 key, const char* name, const ArgsCache* a, u8 st, const char* res, u32 res_len, bool has_result, ImVec2 pos,
                    f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const f32 row_h = px(cm.small_h + cm.pad * 0.7f), pad = px(cm.pad * 0.9f);
    const bool open = chat_part_open(key);
    const bool error = st == TS_ERROR;
    f32 h = row_h;
    if (open) h += tool_body(a, res, res_len, has_result, error, ImVec2(pos.x + pad, pos.y + row_h), w - 2 * pad, true) + px(pad * 0.8f);
    if (measure) {
        chat_find_measure_sub_range(CHAT_SUB_HEAD, CHAT_SUB_SUMMARY, pos.y, pos.y + row_h);
        return h;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 bg = error ? theme_mix(g_pal.surface, g_pal.error, theme_is_dark() ? 0.12f : 0.07f) : g_pal.container;
    const ImVec4 border = error ? theme_mix(g_pal.outline_variant, g_pal.error, 0.35f) : g_pal.outline_variant;
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID((void*)(uintptr_t)key);
    const bool clicked = ImGui::InvisibleButton("##tool", ImVec2(w, row_h));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    if (clicked) chat_part_toggle(key);
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const f32 round = px(cm.size * 0.3f);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), col32(bg), round);
    if (hovered) ui_hot_rect(dl, pos, ImVec2(pos.x + w, pos.y + row_h));      // no hover box: the row's text lights up
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), col32(border), round);
    const f32 cy = pos.y + row_h * 0.5f, ir = px(cm.small * 0.45f);
    status_icon(dl, st, ImVec2(pos.x + pad + ir, cy), ir);
    f32 x = pos.x + pad + ir * 2 + px(cm.small * 0.6f);
    const f32 ty = pos.y + px((row_h - cm.small) * 0.5f) - 1;
    const f32 right = pos.x + w - pad - px(cm.small * 1.2f);
    dl->PushClipRect(ImVec2(x, pos.y), ImVec2(right, pos.y + row_h), true);
    // Harness titles can be a whole multi-line command; the summary then repeats it, so it is left out.
    char title[200];
    one_line(title, sizeof(title), name, (u32)strlen(name));
    chat_find_set_sub(CHAT_SUB_HEAD);
    draw_clipped(dl, g_fonts.bold, cm.small, ImVec2(x, ty), right, pos.y, row_h, col32(g_pal.on_surface), title);
    x += text_width(g_fonts.bold, cm.small, title, title + strlen(title)) + px(cm.small * 0.7f);
    if (a && a->summary[0] && strcmp(a->summary, title)) {
        chat_find_set_sub(CHAT_SUB_SUMMARY);
        draw_clipped(dl, g_fonts.mono, cm.small, ImVec2(x, ty), right, pos.y, row_h, col32(g_pal.on_surface_variant), a->summary);
    }
    dl->PopClipRect();
    ui_icon(dl, ImVec2(pos.x + w - pad - px(cm.small * 0.4f), pos.y + row_h * 0.5f), open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT,
            px(cm.small * 0.7f), col32(g_pal.on_surface_variant));
    if (open) tool_body(a, res, res_len, has_result, error, ImVec2(pos.x + pad, pos.y + row_h), w - 2 * pad, false);
    return h;
}

// A result the agent hasn't marked finished yet (harness: still streaming, or cut off when committed).
static bool unfinished(const ChatPart* r) { return r->open || (r->flags & PF_PARTIAL); }

// The result of a call in a committed piece of a running harness turn may still be in the live stream.
static bool live_result(const char* id, ChatPart* out) {
    const StreamAccum* a = chat_live();
    if (!a || !id || !id[0]) return false;
    for (u32 i = a->count; i-- > 0;) {
        const StreamBlock* b = &a->blocks[i];
        if (b->kind != PART_TOOL_RESULT || strcmp(b->id, id)) continue;
        *out = {};
        out->kind = PART_TOOL_RESULT;
        out->flags = b->flags;
        out->open = b->open;
        out->text = b->text.data ? b->text.data : "";
        out->text_len = b->text.count ? (u32)strlen(out->text) : 0;
        return true;
    }
    return false;
}

// The call's result (`res`: paired in its message, else looked up by id in the transcript / live stream) and status.
static u8 call_status(const ChatPart* call, const ChatPart* res, bool live, ChatPart* from_tr, ChatPart* from_live, const ChatPart** out) {
    if (!live && (!res || unfinished(res))) {
        if (const Part* tp = find_result(call->id)) {
            const Transcript* t = chat_transcript();
            *from_tr = {};
            from_tr->kind = PART_TOOL_RESULT;
            from_tr->flags = tp->flags;
            from_tr->text = tr_s(t, tp->text);
            from_tr->text_len = (u32)strlen(from_tr->text);
            if (!res || !unfinished(from_tr)) res = from_tr;
        }
        if ((!res || unfinished(res)) && live_result(call->id, from_live)) res = from_live;
    }
    *out = res;
    if (res && (res->flags & PF_ERROR)) return TS_ERROR;
    if (res && !unfinished(res)) return TS_OK;
    return chat_running() ? TS_RUNNING : TS_PENDING;
}

f32 chat_tool_draw(const ChatPart* call, const ChatPart* res, bool live, ImVec2 pos, f32 width, bool measure) {
    const ArgsCache* a = args_info(call);
    ChatPart from_tr, from_live;
    const u8 st = call_status(call, res, live, &from_tr, &from_live, &res);
    const char* text = res ? res->text : "";
    const u32 len = res ? res->text_len : 0;
    const bool shown = res && (len || !unfinished(res));
    return tool_row(call->key, call->name && call->name[0] ? call->name : "tool", a, st, text, len, shown, pos, width, measure);
}

void chat_tool_texts(const ChatPart* call, const ChatPart* paired_res, bool live, bool include_body, ChatToolTexts* out) {
    *out = {};
    const ArgsCache* a = args_info(call);
    const char* raw_name = call->name && call->name[0] ? call->name : "tool";
    one_line(out->title, sizeof(out->title), raw_name, (u32)strlen(raw_name));
    out->summary = (a && a->summary[0] && strcmp(a->summary, out->title)) ? a->summary : "";
    if (!include_body) return;
    if (a && a->pretty.count) {
        u32 hidden = 0;
        out->input = a->pretty.data;
        out->input_len = shown_len(a->pretty.data, a->pretty.count, &hidden);
    }
    ChatPart from_tr, from_live;
    const ChatPart* res = paired_res;
    call_status(call, res, live, &from_tr, &from_live, &res);
    const char* text = res ? res->text : "";
    const u32 len = res ? res->text_len : 0;
    out->has_result = res && (len || !unfinished(res));
    if (out->has_result && len) {
        u32 hidden = 0;
        out->output = text;
        out->output_len = shown_len(text, len, &hidden);
    }
}

void chat_result_texts(const ChatPart* res, bool include_body, ChatToolTexts* out) {
    *out = {};
    str_copy(out->title, sizeof(out->title), "Tool result");
    out->summary = "";
    out->has_result = true;
    if (include_body && res->text_len) {
        u32 hidden = 0;
        out->output = res->text;
        out->output_len = shown_len(res->text, res->text_len, &hidden);
    }
}

// ---- runs ----------------------------------------------------------------------------------------------

void chat_run_texts(const ChatRun* r, bool open, ChatRunTexts* out) {
    *out = {};
    struct NameCount { const char* name; u32 n; };
    NameCount names[6] = {};
    u32 name_count = 0, extra = 0;
    bool running = false, pending = false, failed = false;
    ChatPart last_running = {};
    const u32 live_base = chat_transcript()->parts.count;
    for (u32 seq = r->first; seq <= r->last; ++seq) {
        ChatPart c;
        if (!chat_seq_part(seq, &c) || c.kind != PART_TOOL_CALL) continue;
        const bool live = seq >= live_base;
        ChatPart paired = {}, from_tr, from_live;
        const ChatPart* res = live && live_result(c.id, &paired) ? &paired : nullptr;
        const u8 st = call_status(&c, res, live, &from_tr, &from_live, &res);
        if (st == TS_RUNNING) { running = true; last_running = c; }
        pending |= st == TS_PENDING;
        failed |= st == TS_ERROR;
        const char* nm = c.name && c.name[0] ? c.name : "tool";
        u32 k = 0;
        while (k < name_count && strcmp(names[k].name, nm)) ++k;
        if (k < name_count) ++names[k].n;
        else if (name_count < ARRAY_COUNT(names)) names[name_count++] = { nm, 1 };
        else ++extra;
    }
    out->status = running ? TS_RUNNING : pending ? TS_PENDING : failed ? TS_ERROR : TS_OK;
    snprintf(out->title, sizeof(out->title), "%u tool calls", r->calls);
    if (running && !open) {
        out->running_closed = true;
        const ArgsCache* a = args_info(&last_running);
        const char* full = last_running.name && last_running.name[0] ? last_running.name : "tool";
        one_line(out->running_name, sizeof(out->running_name), full, (u32)strlen(full));
        if (a->summary[0] && strcmp(a->summary, out->running_name))
            str_copy(out->summary, sizeof(out->summary), a->summary);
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

f32 chat_run_draw(const ChatRun* r, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const f32 row_h = px(cm.small_h + cm.pad * 0.7f), pad = px(cm.pad * 0.9f);
    if (measure) {
        chat_find_measure_sub_range(CHAT_SUB_RUN_TITLE, CHAT_SUB_RUN_SUMMARY, pos.y, pos.y + row_h);
        return row_h;
    }
    const bool open = chat_part_open(r->key);
    ChatRunTexts rt;
    chat_run_texts(r, open, &rt);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID((void*)(uintptr_t)r->key);
    const bool clicked = ImGui::InvisibleButton("##run", ImVec2(w, row_h));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    if (clicked) {
        chat_part_toggle(r->key);
        chat_layout_invalidate();       // the run's calls in later messages change height too
    }
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const f32 round = px(cm.size * 0.3f);
    const ImVec2 br(pos.x + w, pos.y + row_h);
    dl->AddRectFilled(pos, br, col32(g_pal.container), round);
    if (hovered) ui_hot_rect(dl, pos, br);
    dl->AddRect(pos, br, col32(g_pal.outline_variant), round);
    const f32 cy = pos.y + row_h * 0.5f, ir = px(cm.small * 0.45f);
    status_icon(dl, rt.status, ImVec2(pos.x + pad + ir, cy), ir);
    f32 x = pos.x + pad + ir * 2 + px(cm.small * 0.6f);
    const f32 ty = pos.y + px((row_h - cm.small) * 0.5f) - 1;
    const f32 right = pos.x + w - pad - px(cm.small * 1.2f);
    dl->PushClipRect(ImVec2(x, pos.y), ImVec2(right, pos.y + row_h), true);
    chat_find_set_sub(CHAT_SUB_RUN_TITLE, 0);
    chat_find_line(dl, g_fonts.bold, cm.small, ImVec2(x, ty), right, pos.y, row_h, rt.title, (u32)strlen(rt.title));
    dl->AddText(g_fonts.bold, cm.small, ImVec2(x, ty), col32(g_pal.on_surface), rt.title);
    x += text_width(g_fonts.bold, cm.small, rt.title, rt.title + strlen(rt.title)) + px(cm.small * 0.7f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    if (rt.running_closed) {    // what it is doing now: the newest running call
        chat_find_set_sub(CHAT_SUB_RUN_SUMMARY, 0);
        draw_clipped(dl, g_fonts.regular, cm.small, ImVec2(x, ty), right, pos.y, row_h, col32(g_pal.on_surface), rt.running_name);
        x += text_width(g_fonts.regular, cm.small, rt.running_name, rt.running_name + strlen(rt.running_name)) + px(cm.small * 0.7f);
        if (rt.summary[0]) {
            chat_find_set_sub(CHAT_SUB_RUN_SUMMARY, 1);
            draw_clipped(dl, g_fonts.mono, cm.small, ImVec2(x, ty), right, pos.y, row_h, dim, rt.summary);
        }
    } else {                    // "Bash ×4 · Read · Write"
        chat_find_set_sub(CHAT_SUB_RUN_SUMMARY, 0);
        draw_clipped(dl, g_fonts.regular, cm.small, ImVec2(x, ty), right, pos.y, row_h, dim, rt.summary);
    }
    dl->PopClipRect();
    ui_icon(dl, ImVec2(pos.x + w - pad - px(cm.small * 0.4f), cy), open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(cm.small * 0.7f), dim);
    return row_h;
}

f32 chat_result_draw(const ChatPart* res, ImVec2 pos, f32 width, bool measure) {
    static ArgsCache empty;
    const u8 st = (res->flags & PF_ERROR) ? TS_ERROR : TS_OK;
    return tool_row(res->key, "Tool result", &empty, st, res->text, res->text_len, true, pos, width, measure);
}
