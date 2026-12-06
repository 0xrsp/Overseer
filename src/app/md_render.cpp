// Markdown block rendering (app/md_render.h): blocks laid out top to bottom with app/md_flow.h for inline text.
// One code path measures (dl == null) and draws, so virtualized lists get exact heights.
#include "app/chat_find.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/terminal.h"
#include "app/theme.h"
#include "shell/run_code.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---- cache ---------------------------------------------------------------------------------------------

static MdCached s_cache[128];

static u64 text_sig(const char* t, u32 len) {
    u64 h = 0xcbf29ce484222325ull ^ len;
    const u32 n = len < 48 ? len : 48;
    for (u32 i = 0; i < n; ++i) h = (h ^ (u8)t[i]) * 0x100000001b3ull;
    for (u32 i = len - n; i < len; ++i) h = (h ^ (u8)t[i]) * 0x100000001b3ull;
    return h;
}

static void highlight_blocks(MdCached* c) {
    const MdDoc* d = &c->doc;
    c->hl.count = 0;
    c->hl_first.count = c->hl_count.count = 0;
    if (!vec_reserve(&c->hl_first, d->blocks.count) || !vec_reserve(&c->hl_count, d->blocks.count)) return;
    c->hl_first.count = c->hl_count.count = d->blocks.count;
    for (u32 i = 0; i < d->blocks.count; ++i) {
        const MdBlock* b = &d->blocks.data[i];
        c->hl_first.data[i] = c->hl.count;
        if (b->kind == MD_CODE) {
            const u8 lang = hl_lang_from_name(md_buf(d, b->info), b->info_len);
            hl_tokenize(lang, md_buf(d, b->text), b->text_len, &c->hl);
        }
        c->hl_count.data[i] = c->hl.count - c->hl_first.data[i];
    }
}

const MdCached* md_cache_get(u64 key, const char* text, u32 len) {
    if (!text) len = 0;
    const u32 frame = (u32)ImGui::GetFrameCount();
    const u64 sig = text_sig(text ? text : "", len);
    MdCached* slot = nullptr;
    for (MdCached& c : s_cache)
        if (c.key == key && c.doc.blocks.count) { slot = &c; break; }
    if (slot && slot->len == len && slot->sig == sig) {
        slot->last_used = frame;
        return slot;
    }
    if (!slot) {
        slot = &s_cache[0];
        for (MdCached& c : s_cache)
            if (c.last_used < slot->last_used) slot = &c;
    }
    slot->key = key;
    slot->len = len;
    slot->sig = sig;
    slot->last_used = frame;
    md_parse(&slot->doc, text, len);
    highlight_blocks(slot);
    return slot;
}

const MdCached* md_cache_peek(u64 key, const char* text, u32 len) {
    if (!text) len = 0;
    const u64 sig = text_sig(text ? text : "", len);
    for (const MdCached& c : s_cache)
        if (c.key == key && c.doc.blocks.count && c.len == len && c.sig == sig) return &c;
    return nullptr;
}

// ---- layout context ------------------------------------------------------------------------------------

namespace {
struct Ctx {
    const MdCached* c;
    const MdDoc* d;
    ImDrawList* dl;         // null: measure
    f32 size;               // body px
    ImU32 text;             // current body color (quotes dim it)
    f32 max_x;
    f32 tail_w, tail_h;
    bool has_tail;
    f32 origin_y;           // top Y of document (anchors are relative to this)
    Vec<MdSyncAnchor>* anchors;
    u32 list_depth;
};

static void record_anchor(Ctx* cx, const MdBlock* b, f32 y0, f32 y1) {
    if (!cx->anchors || !b) return;
    const u32 end_ln = b->src_end_line > b->src_line ? b->src_end_line : b->src_line + 1;
    const MdSyncAnchor a = { b->src_line, end_ln, y0 - cx->origin_y, y1 - cx->origin_y };
    vec_push(cx->anchors, a);
}
}  // namespace

static const char SPACE[] = " ";

static f32 gap(const Ctx* cx) { return px(cx->size * 0.65f); }

static f32 blocks(Ctx* cx, u32 first, f32 x0, f32 x1, f32 y, bool tight, u32 depth);

static void span_run(Ctx* cx, const MdSpan* s, f32 size, bool bold_all, MdRun* r) {
    *r = {};
    const bool code = s->style & MD_CODE_SPAN;
    r->font = code ? g_fonts.mono : ((s->style & MD_STRONG) || bold_all) ? g_fonts.bold : g_fonts.regular;
    r->size = code ? px(size * 0.9f) : size;
    r->color = cx->text;
    r->italic = (s->style & MD_EM) != 0;
    r->strike = (s->style & MD_STRIKE) != 0;
    if (code) r->bg = col32(g_pal.code_bg);
    if (code) r->color = col32(theme_mix(g_pal.on_surface, g_pal.syntax[HL_STRING], 0.35f));
    if (s->link && s->link <= cx->d->links.count) {
        const MdLink* l = &cx->d->links.data[s->link - 1];
        r->link = s->link;
        r->link_owner = cx->c;
        r->url = md_buf(cx->d, l->url);
        r->url_len = l->url_len;
        r->color = col32(g_pal.primary);
    }
}

// Inline content of a paragraph / heading / cell. Returns the y below it.
static f32 spans(Ctx* cx, const MdBlock* b, f32 x0, f32 x1, f32 y, f32 size, bool bold_all, u8 align = MD_ALIGN_NONE,
                 bool track_tail = false) {
    MdFlow f;
    flow_begin(&f, cx->dl, x0, x1, y, size);
    if (align == MD_ALIGN_CENTER || align == MD_ALIGN_RIGHT) {     // aligned cells: offset single-line content
        f32 w = 0.0f;
        for (u32 i = 0; i < b->span_count; ++i) {
            const MdSpan* s = &cx->d->spans.data[b->span_first + i];
            MdRun r;
            span_run(cx, s, size, bold_all, &r);
            w += s->kind == MD_TEXT ? text_width(r.font, r.size, md_buf(cx->d, s->text), md_buf(cx->d, s->text) + s->len) : 0.0f;
        }
        if (w < x1 - x0) f.x = x0 + (align == MD_ALIGN_CENTER ? px((x1 - x0 - w) * 0.5f) : x1 - x0 - w);
    }
    const f32 clip_bottom = cx->dl ? flow_clip_bottom(cx->dl) : 0.0f;
    chat_find_block((u32)(b - cx->d->blocks.data));
    u32 block_off = 0;
    for (u32 i = 0; i < b->span_count; ++i) {
        if (f.dl && f.y > clip_bottom) f.dl = nullptr;      // rest is below the view: measure only
        const MdSpan* s = &cx->d->spans.data[b->span_first + i];
        if (s->kind == MD_HARDBREAK) { flow_newline(&f); ++block_off; continue; }
        MdRun r;
        span_run(cx, s, size, bold_all, &r);
        if (s->kind == MD_SOFTBREAK) { chat_find_run_offset(block_off); flow_text(&f, &r, SPACE, SPACE + 1); ++block_off; continue; }
        const char* t = md_buf(cx->d, s->text);
        const bool code = s->style & MD_CODE_SPAN;
        const f32 pad = code ? px(size * 0.22f) : 0.0f;
        if (code && f.x + pad < f.x1) f.x += pad;
        const f32 prev_last = f.last_x;
        chat_find_run_offset(block_off);
        flow_text(&f, &r, t, t + s->len);
        block_off += s->len;
        f.x += pad;
        if (code && f.last_x > prev_last) f.last_x += pad;
    }
    if (f.max_x > cx->max_x) cx->max_x = f.max_x;
    if (track_tail) {
        cx->has_tail = true;
        cx->tail_w = f.last_x - x0;
        cx->tail_h = f.line_h;
    }
    return flow_end(&f);
}

static f32 heading(Ctx* cx, const MdBlock* b, f32 x0, f32 x1, f32 y) {
    static const f32 SCALE[7] = { 1.0f, 1.5f, 1.3f, 1.15f, 1.05f, 1.0f, 1.0f };
    const f32 size = px(cx->size * SCALE[b->level <= 6 ? b->level : 6]);
    f32 end = spans(cx, b, x0, x1, y, size, true);
    if (b->level <= 2) {
        if (cx->dl) cx->dl->AddRectFilled(ImVec2(x0, end + 2), ImVec2(x1, end + 3), col32(g_pal.outline_variant));
        end += 4;
    }
    return end;
}

// ---- code block ----------------------------------------------------------------------------------------

// Highlighted, char-wrapped lines of a code block starting at y. Returns the y below the last line.
static f32 code_lines(Ctx* cx, ImDrawList* dl, u32 id, const MdBlock* b, f32 x0, f32 x1, f32 y, f32 mono) {
    const char* code = md_buf(cx->d, b->text);
    MdFlow f;
    flow_begin(&f, dl, x0, x1, y, mono, 1.4f);
    f.base = px((f.line_h - mono) * 0.5f + font_ascent(g_fonts.mono, mono));
    const u32 hl0 = id < cx->c->hl_first.count ? cx->c->hl_first.data[id] : 0;
    const u32 hln = id < cx->c->hl_count.count ? cx->c->hl_count.data[id] : 0;
    const HlSpan* hs = cx->c->hl.data + hl0;
    const f32 clip_top = dl ? flow_clip_top(dl) - f.line_h : 0.0f, clip_bottom = dl ? flow_clip_bottom(dl) : 0.0f;
    MdRun r = {};
    r.font = g_fonts.mono;
    r.size = mono;
    chat_find_block(id);
    u32 i = 0, si = 0;
    const u32 len = b->text_len;
    while (i <= len) {
        u32 e = i;
        while (e < len && code[e] != '\n') ++e;
        f.dl = dl && f.y >= clip_top && f.y <= clip_bottom ? dl : nullptr;     // off-screen lines: layout only
        u32 k = i;
        while (k < e) {
            while (si < hln && hs[si].start + hs[si].len <= k) ++si;
            u32 run_end = e;
            u8 cls = HL_TEXT;
            if (si < hln && hs[si].start <= k) {
                cls = hs[si].cls;
                run_end = hs[si].start + hs[si].len < e ? hs[si].start + hs[si].len : e;
            } else if (si < hln && hs[si].start < e) {
                run_end = hs[si].start;
            }
            r.color = col32(g_pal.syntax[cls < 16 ? cls : 0]);
            chat_find_run_offset(k);
            flow_text(&f, &r, code + k, code + run_end);
            k = run_end;
        }
        if (e >= len) break;
        flow_newline(&f);
        i = e + 1;
    }
    if (f.max_x > cx->max_x) cx->max_x = f.max_x;
    return flow_end(&f);
}

// A text button of the code block header (no box, the label lights up while hovered: theme_hot), right-aligned at
// *right, which moves left past it. Returns true when clicked.
static bool header_button(const char* label, f32* right, f32 y, f32 small) {
    const char* shown_end = strstr(label, "###");
    const f32 bw = text_width(g_fonts.regular, small, label, shown_end ? shown_end : label + strlen(label)) + px(small);
    *right -= bw;
    ImGui::SetCursorScreenPos(ImVec2(*right, y));
    ImGui::PushFont(g_fonts.regular, small * ImGui::GetStyle().FontSizeBase / ImGui::GetFontSize());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(px(small * 0.5f), px(small * 0.25f)));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme_hot());
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme_hot());
    const bool clicked = ImGui::Button(label, ImVec2(bw, 0));
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    return clicked;
}

static f32 code_block(Ctx* cx, u32 id, const MdBlock* b, f32 x0, f32 x1, f32 y) {
    const f32 small = px(cx->size * 0.85f), mono = px(cx->size * 0.9f);
    const f32 head_h = px(small * 1.9f), pad = px(cx->size * 0.7f), vpad = px(pad * 0.6f);
    const char* code = md_buf(cx->d, b->text);
    ImDrawList* dl = cx->dl;
    const f32 bottom = code_lines(cx, nullptr, id, b, x0 + pad, x1 - pad, y + head_h + vpad, mono) + vpad;
    if (cx->max_x < x0 + px(cx->size * 16)) cx->max_x = x0 + px(cx->size * 16);
    if (!dl) return bottom;
    dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, bottom), col32(g_pal.code_bg), 3.0f);
    dl->AddRect(ImVec2(x0, y), ImVec2(x1, bottom), col32(g_pal.outline_variant), 3.0f);
    dl->AddRectFilled(ImVec2(x0 + 1, y + head_h), ImVec2(x1 - 1, y + head_h + 1), col32(g_pal.outline_variant));
    code_lines(cx, dl, id, b, x0 + pad, x1 - pad, y + head_h + vpad, mono);
    // Header: language, Copy.
    const u8 lang = hl_lang_from_name(md_buf(cx->d, b->info), b->info_len);
    char label[64];
    if (lang) snprintf(label, sizeof(label), "%s", hl_lang_name(lang));
    else if (b->info_len) snprintf(label, sizeof(label), "%.*s", (int)(b->info_len < 40 ? b->info_len : 40), md_buf(cx->d, b->info));
    else snprintf(label, sizeof(label), "code");
    const f32 ty = y + px((head_h - small) * 0.5f);
    dl->AddText(g_fonts.regular, small, ImVec2(x0 + pad, ty), col32(g_pal.on_surface_variant), label);
    if (b->flags & MD_UNCLOSED) {
        const f32 lw = text_width(g_fonts.regular, small, label, label + strlen(label));
        dl->AddText(g_fonts.regular, small, ImVec2(x0 + pad + lw + 6, ty), col32(g_pal.on_surface_variant, 0.6f), "\xE2\x80\xA6");
    }
    static u64 s_copied_key;
    static f64 s_copied_at;
    const u64 key = cx->c->key * 4096 + id;
    const bool copied = s_copied_key == key && ImGui::GetTime() - s_copied_at < 1.5;
    const f32 head_y = y + px((head_h - small * 1.5f) * 0.5f);
    ImGui::PushID((void*)(uintptr_t)key);
    f32 right = x1 - pad * 0.5f;
    if (header_button(copied ? "Copied###copy" : "Copy###copy", &right, head_y, small)) {
        char* tmp = (char*)malloc(b->text_len + 1);
        if (tmp) {
            memcpy(tmp, code, b->text_len);
            tmp[b->text_len] = 0;
            ImGui::SetClipboardText(tmp);
            free(tmp);
            s_copied_key = key;
            s_copied_at = ImGui::GetTime();
        }
    }
    // Shell blocks: Run types the block into a new tab of its shell (not while the fence is still streaming).
    const u8 shell = run_shell_from_fence(md_buf(cx->d, b->info), b->info_len);
    if (shell != RUN_NONE && !(b->flags & MD_UNCLOSED)) {
        right -= px(small * 0.25f);
        if (header_button(ICON_PLAY " Run###run", &right, head_y, small)) terminal_run_code(shell, code, b->text_len);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Run in a new %s terminal tab", run_shell_name(shell));
    }
    ImGui::PopID();
    return bottom;
}

// ---- table ---------------------------------------------------------------------------------------------

static f32 natural_width(Ctx* cx, const MdBlock* cell, bool bold) {
    f32 w = 0.0f;
    for (u32 i = 0; i < cell->span_count; ++i) {
        const MdSpan* s = &cx->d->spans.data[cell->span_first + i];
        MdRun r;
        span_run(cx, s, cx->size, bold, &r);
        const char* t = md_buf(cx->d, s->text);
        w += s->kind == MD_TEXT ? text_width(r.font, r.size, t, t + s->len) + ((s->style & MD_CODE_SPAN) ? px(cx->size * 0.44f) : 0.0f)
                                : text_width(r.font, r.size, SPACE, SPACE + 1);
    }
    return w;
}

static f32 table(Ctx* cx, u32 id, const MdBlock* t, f32 x0, f32 x1, f32 y) {
    const u32 cols = t->number < MD_MAX_COLS ? (t->number ? t->number : 1) : MD_MAX_COLS;
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 cpx = st.CellPadding.x, cpy = st.CellPadding.y;
    f32 nat[MD_MAX_COLS] = {}, w[MD_MAX_COLS];
    for (u32 row = t->first_child; row != MD_NONE; row = cx->d->blocks.data[row].next) {
        const MdBlock* rb = &cx->d->blocks.data[row];
        u32 c = 0;
        for (u32 cell = rb->first_child; cell != MD_NONE && c < cols; cell = cx->d->blocks.data[cell].next, ++c) {
            const f32 n = natural_width(cx, &cx->d->blocks.data[cell], rb->flags & MD_HEADER) + 1.0f;
            if (n > nat[c]) nat[c] = n;
        }
    }
    const f32 min_w = px(cx->size * 2.5f);
    f32 avail = (x1 - x0) - cols * (2.0f * cpx + 1.0f) - 1.0f, sum = 0.0f;
    if (avail < cols * min_w) avail = cols * min_w;
    for (u32 c = 0; c < cols; ++c) {
        if (nat[c] < min_w) nat[c] = min_w;
        w[c] = nat[c];
        sum += nat[c];
    }
    if (sum > avail) {      // shrink the wide columns: narrow ones keep their natural width
        bool fixed[MD_MAX_COLS] = {};
        f32 left = avail;
        u32 n_left = cols;
        for (bool again = true; again && n_left;) {
            again = false;
            for (u32 c = 0; c < cols; ++c)
                if (!fixed[c] && nat[c] <= left / n_left) {
                    fixed[c] = true;
                    left -= nat[c];
                    --n_left;
                    again = true;
                }
        }
        f32 rest = 0.0f;
        for (u32 c = 0; c < cols; ++c) rest += fixed[c] ? 0.0f : nat[c];
        for (u32 c = 0; c < cols; ++c)
            if (!fixed[c]) w[c] = px(left * nat[c] / (rest > 0 ? rest : 1.0f));
    }
    for (u32 c = 0; c < cols; ++c) w[c] = px(w[c]);

    if (!cx->dl) {      // measure: rows = tallest cell + padding (ImGui borders overlap cell padding)
        f32 h = 0.0f;
        for (u32 row = t->first_child; row != MD_NONE; row = cx->d->blocks.data[row].next) {
            const MdBlock* rb = &cx->d->blocks.data[row];
            const f32 row_top = y + h;
            f32 rh = 0.0f;
            u32 c = 0;
            for (u32 cell = rb->first_child; cell != MD_NONE && c < cols; cell = cx->d->blocks.data[cell].next, ++c) {
                const f32 cy = row_top + cpy;
                const f32 ch = spans(cx, &cx->d->blocks.data[cell], 0, w[c], cy, cx->size, rb->flags & MD_HEADER) - cy;
                if (ch > rh) rh = ch;
            }
            h += rh + 2.0f * cpy;
            record_anchor(cx, rb, row_top, y + h);
        }
        f32 tw = x0 + 1.0f;
        for (u32 c = 0; c < cols; ++c) tw += w[c] + 2.0f * cpx + 1.0f;
        if (tw > cx->max_x) cx->max_x = tw;
        return y + h;
    }
    // Snap cursor y to a whole pixel so ImGui::EndTable()'s ImCeil(RowPosY2) doesn't vary the height with frac(y).
    const f32 sy = floorf(y + 0.5f);
    ImGui::SetCursorScreenPos(ImVec2(x0, sy));
    char tid[32];
    snprintf(tid, sizeof(tid), "##mdt%llu_%u", (unsigned long long)cx->c->key, id);
    const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX;
    f32 end = y;
    if (ImGui::BeginTable(tid, (int)cols, flags)) {
        for (u32 c = 0; c < cols; ++c) ImGui::TableSetupColumn(nullptr, ImGuiTableColumnFlags_WidthFixed, w[c]);
        for (u32 row = t->first_child; row != MD_NONE; row = cx->d->blocks.data[row].next) {
            const MdBlock* rb = &cx->d->blocks.data[row];
            const bool header = rb->flags & MD_HEADER;
            ImGui::TableNextRow(header ? ImGuiTableRowFlags_Headers : 0);
            if (header) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
            u32 c = 0;
            f32 ry0 = 0.0f, ry1 = 0.0f;
            bool have_ry = false;
            for (u32 cell = rb->first_child; cell != MD_NONE && c < cols; cell = cx->d->blocks.data[cell].next, ++c) {
                ImGui::TableSetColumnIndex((int)c);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                cx->dl = ImGui::GetWindowDrawList();
                const MdBlock* cb = &cx->d->blocks.data[cell];
                const f32 h = spans(cx, cb, p.x, p.x + w[c], p.y, cx->size, header, cb->align) - p.y;
                if (!have_ry || p.y < ry0) ry0 = p.y;
                if (!have_ry || p.y + h > ry1) ry1 = p.y + h;
                have_ry = true;
                ImGui::Dummy(ImVec2(w[c], h));
            }
            if (have_ry) record_anchor(cx, rb, ry0 - cpy, ry1 + cpy);
        }
        ImGui::EndTable();
        end = y + (ImGui::GetItemRectMax().y - sy);
        if (ImGui::GetItemRectMax().x > cx->max_x) cx->max_x = ImGui::GetItemRectMax().x;
    }
    cx->dl = ImGui::GetWindowDrawList();
    return end;
}

// ---- lists / quotes ------------------------------------------------------------------------------------

static f32 list(Ctx* cx, const MdBlock* l, f32 x0, f32 x1, f32 y, u32 depth) {
    const bool ordered = l->flags & MD_ORDERED, tight = !(l->flags & MD_LOOSE);
    u32 count = 0;
    bool tasks = false;
    for (u32 it = l->first_child; it != MD_NONE; it = cx->d->blocks.data[it].next, ++count)
        if (cx->d->blocks.data[it].flags & MD_TASK) tasks = true;
    char num[24];
    f32 gutter = px(cx->size * 1.4f);
    if (ordered) {
        snprintf(num, sizeof(num), "%u.", l->number + (count ? count - 1 : 0));
        gutter = text_width(g_fonts.regular, cx->size, num, num + strlen(num)) + px(cx->size * 0.6f);
    }
    if (tasks) gutter = px(cx->size * 1.6f);
    if (x1 - x0 < gutter + cx->size * 6) gutter = px(cx->size * 0.8f);      // too deep: stop indenting much
    const f32 line_h = px(cx->size * 1.45f), base = px((line_h - cx->size) * 0.5f + font_ascent(g_fonts.regular, cx->size));
    const ImU32 marker = col32(g_pal.on_surface_variant);
    ++cx->list_depth;
    u32 n = 0;
    for (u32 it = l->first_child; it != MD_NONE; it = cx->d->blocks.data[it].next, ++n) {
        const MdBlock* ib = &cx->d->blocks.data[it];
        if (n) y += tight ? px(cx->size * 0.2f) : gap(cx);
        if (cx->dl) {
            if (ib->flags & MD_TASK) {
                const f32 bs = px(cx->size * 0.9f), by = y + px((line_h - bs) * 0.5f);
                const bool on = ib->flags & MD_CHECKED;
                if (on) cx->dl->AddRectFilled(ImVec2(x0, by), ImVec2(x0 + bs, by + bs), col32(g_pal.primary), 2.0f);
                else cx->dl->AddRect(ImVec2(x0, by), ImVec2(x0 + bs, by + bs), col32(g_pal.outline), 2.0f);
                if (on) ImGui::RenderCheckMark(cx->dl, ImVec2(x0 + bs * 0.18f, by + bs * 0.18f), col32(g_pal.on_primary), bs * 0.64f);
            } else if (ordered) {
                snprintf(num, sizeof(num), "%u.", l->number + n);
                const f32 nw = text_width(g_fonts.regular, cx->size, num, num + strlen(num));
                cx->dl->AddText(g_fonts.regular, cx->size, ImVec2(x0 + gutter - px(cx->size * 0.45f) - nw, y + base - font_ascent(g_fonts.regular, cx->size)),
                                marker, num);
            } else {
                const f32 r = px(cx->size * 0.17f), cxp = x0 + px(cx->size * 0.45f), cyp = y + px(line_h * 0.5f);
                if (cx->list_depth % 2) cx->dl->AddCircleFilled(ImVec2(cxp, cyp), r, marker, 12);
                else cx->dl->AddCircle(ImVec2(cxp, cyp), r, marker, 12, 1.2f);
            }
        }
        const ImU32 saved = cx->text;
        if ((ib->flags & MD_TASK) && (ib->flags & MD_CHECKED)) cx->text = col32(g_pal.on_surface_variant);
        if (ib->first_child == MD_NONE) {
            record_anchor(cx, ib, y, y + line_h);
            y += line_h;
        } else {
            y = blocks(cx, ib->first_child, x0 + gutter, x1, y, tight, depth + 1);
        }
        cx->text = saved;
    }
    --cx->list_depth;
    return y;
}

static f32 quote(Ctx* cx, const MdBlock* q, f32 x0, f32 x1, f32 y, u32 depth) {
    const f32 indent = x1 - x0 > cx->size * 8 ? px(cx->size * 0.9f) : px(cx->size * 0.4f);
    const ImU32 saved = cx->text;
    cx->text = col32(theme_mix(g_pal.on_surface, g_pal.on_surface_variant, 0.6f));
    const f32 end = q->first_child == MD_NONE ? y : blocks(cx, q->first_child, x0 + indent, x1, y, false, depth + 1);
    cx->text = saved;
    if (cx->dl) cx->dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + px(cx->size * 0.2f), end), col32(g_pal.outline_variant), 2.0f);
    return end;
}

// ---- blocks --------------------------------------------------------------------------------------------

static f32 block(Ctx* cx, u32 id, f32 x0, f32 x1, f32 y, u32 depth) {
    const MdBlock* b = &cx->d->blocks.data[id];
    switch (b->kind) {
        case MD_PARAGRAPH: {
            const f32 end = spans(cx, b, x0, x1, y, cx->size, false, MD_ALIGN_NONE, depth == 0);
            record_anchor(cx, b, y, end);
            return end;
        }
        case MD_HEADING: {
            const f32 end = heading(cx, b, x0, x1, y);
            record_anchor(cx, b, y, end);
            return end;
        }
        case MD_CODE: {
            const f32 end = code_block(cx, id, b, x0, x1, y);
            record_anchor(cx, b, y, end);
            return end;
        }
        case MD_QUOTE: return quote(cx, b, x0, x1, y, depth);
        case MD_LIST: return list(cx, b, x0, x1, y, depth);
        case MD_TABLE: return table(cx, id, b, x0, x1, y);
        case MD_RULE: {
            const f32 h = px(cx->size * 0.8f);
            if (cx->dl) cx->dl->AddRectFilled(ImVec2(x0, y + px(h * 0.5f)), ImVec2(x1, y + px(h * 0.5f) + 1), col32(g_pal.outline_variant));
            record_anchor(cx, b, y, y + h);
            return y + h;
        }
        default: return y;
    }
}

static f32 blocks(Ctx* cx, u32 first, f32 x0, f32 x1, f32 y, bool tight, u32 depth) {
    if (depth > 2 * MD_MAX_DEPTH + 8) return y;
    bool any = false;
    for (u32 id = first; id != MD_NONE; id = cx->d->blocks.data[id].next) {
        const MdBlock* b = &cx->d->blocks.data[id];
        if (any) {
            f32 g = tight ? 0.0f : gap(cx);
            if (b->kind == MD_HEADING) g = px(cx->size * (b->level <= 2 ? 1.1f : 0.9f));
            if (tight && b->kind != MD_PARAGRAPH) g = px(cx->size * 0.25f);
            y += g;
        }
        if (depth == 0) cx->has_tail = false;
        y = block(cx, id, x0, x1, y, depth);
        any = true;
    }
    return y;
}

f32 md_draw(const MdCached* c, ImVec2 pos, f32 width, bool measure_only, const MdDrawOpts* opts, f32* max_w) {
    Ctx cx = {};
    cx.c = c;
    cx.d = &c->doc;
    cx.dl = measure_only ? nullptr : ImGui::GetWindowDrawList();
    cx.size = md_body_size();
    if (opts && opts->scale > 0.0f) cx.size = px(cx.size * opts->scale);
    cx.text = col32(opts && opts->color.w > 0.0f ? opts->color : g_pal.on_surface);
    cx.max_x = pos.x;
    cx.origin_y = pos.y;
    cx.anchors = opts ? opts->anchors : nullptr;
    if (cx.anchors) cx.anchors->count = 0;
    if (width < cx.size * 4) width = cx.size * 4;
    f32 end = pos.y;
    if (c->doc.blocks.count && c->doc.blocks.data[0].first_child != MD_NONE)
        end = blocks(&cx, c->doc.blocks.data[0].first_child, pos.x, pos.x + width, pos.y, false, 0);
    if (max_w) *max_w = cx.max_x - pos.x;
    if (opts && opts->tail_w) *opts->tail_w = cx.has_tail ? cx.tail_w : -1.0f;
    if (opts && opts->tail_h) *opts->tail_h = cx.has_tail ? cx.tail_h : 0.0f;
    return end - pos.y;
}
