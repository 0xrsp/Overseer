// Diff view of one changed file (app/changes_panel.h): rows from text/diff (app/changes_panel_rows.h), drawn with a list
// clipper so only visible rows cost anything. Lines are monospace with syntax colors (text/highlight over the whole
// file, looked up per line), changed words of paired lines get a stronger background, tabs expand to 4 columns.
#include "app/changes_panel.h"
#include "app/changes_panel_rows.h"
#include "app/md_flow.h"
#include "app/theme.h"
#include "text/highlight.h"
#include <stdio.h>
#include <string.h>

namespace {
struct DiffCache {
    char path[1024];
    u32 before_len, after_len;
    bool split;
    bool valid;
    DiffResult r;
    Vec<DiffRow> rows;
    Vec<HlSpan> hl_a, hl_b;
    u32 max_line;           // for the gutter width
};
}  // namespace

static DiffCache s_diff;
static Vec<DiffRange> s_wa, s_wb;   // word ranges of the row being drawn

void changes_diff_reset() { s_diff.valid = false; }

static u8 lang_of(const char* path) {
    const char* dot = strrchr(path, '.');
    const char* slash = strrchr(path, '\\');
    if (!dot || (slash && dot < slash)) return HL_NONE;
    return hl_lang_from_name(dot + 1, (u32)strlen(dot + 1));
}

static void rebuild(const ChangeFile* f, bool split) {
    DiffCache* d = &s_diff;
    const bool same_file = d->valid && !strcmp(d->path, f->path) && d->before_len == f->before_len && d->after_len == f->after_len;
    if (same_file && d->split == split) return;
    if (!same_file) {
        diff_free(&d->r);
        d->hl_a.count = d->hl_b.count = 0;
        diff_lines(&d->r, f->before ? f->before : "", f->before_len, f->after ? f->after : "", f->after_len, 3);
        const u8 lang = lang_of(f->path);
        if (lang != HL_NONE) {
            if (f->before) hl_tokenize(lang, f->before, f->before_len, &d->hl_a);
            if (f->after) hl_tokenize(lang, f->after, f->after_len, &d->hl_b);
        }
        d->max_line = d->r.a.count > d->r.b.count ? d->r.a.count : d->r.b.count;
        snprintf(d->path, sizeof(d->path), "%s", f->path);
        d->before_len = f->before_len;
        d->after_len = f->after_len;
    }
    diff_rows_build(&d->r, split, &d->rows);
    d->split = split;
    d->valid = true;
}

// ---- one code line -------------------------------------------------------------------------------------

namespace {
struct LineStyle {
    ImFont* font;
    f32 size;
    f32 space_w;
};
}  // namespace

// x advance of text[0..n) starting at column origin x0 (tabs to the next multiple of 4 spaces).
static f32 advance(const LineStyle& ls, const char* s, u32 n, f32 x, f32 x0) {
    u32 i = 0;
    while (i < n) {
        if (s[i] == '\t') {
            const f32 tab = ls.space_w * 4;
            x = x0 + ((f32)(i32)((x - x0) / tab) + 1) * tab;
            ++i;
            continue;
        }
        u32 j = i;
        while (j < n && s[j] != '\t') ++j;
        x += text_width(ls.font, ls.size, s + i, s + j);
        i = j;
    }
    return x;
}

static u32 first_span(const Vec<HlSpan>* hl, u32 off) {
    u32 lo = 0, hi = hl->count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (hl->data[mid].start + hl->data[mid].len <= off) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static void draw_line(ImDrawList* dl, const LineStyle& ls, ImVec2 at, f32 clip_x, f32 row_h, const char* text, DiffLine ln,
                      const Vec<HlSpan>* hl, const Vec<DiffRange>* words, ImU32 word_bg) {
    const char* s = text + ln.off;
    const f32 x0 = at.x;
    if (words)
        for (u32 k = 0; k < words->count; ++k) {
            const DiffRange* w = &words->data[k];
            if (w->off >= ln.len) continue;
            const u32 end = w->off + w->len < ln.len ? w->off + w->len : ln.len;
            const f32 a = advance(ls, s, w->off, x0, x0), b = advance(ls, s, end, x0, x0);
            if (a > clip_x) break;
            dl->AddRectFilled(ImVec2(a, at.y), ImVec2(b < clip_x ? b : clip_x, at.y + row_h), word_bg, 2.0f);
        }
    const f32 ty = at.y + px((row_h - ls.size) * 0.5f);
    u32 sp = hl ? first_span(hl, ln.off) : 0;
    f32 x = x0;
    u32 i = 0;
    while (i < ln.len && x < clip_x) {
        const u32 abs = ln.off + i;
        while (hl && sp < hl->count && hl->data[sp].start + hl->data[sp].len <= abs) ++sp;
        u8 cls = HL_TEXT;
        u32 end = ln.len;
        if (hl && sp < hl->count) {
            const HlSpan* h = &hl->data[sp];
            const u32 e = h->start <= abs ? h->start + h->len - ln.off : h->start - ln.off;
            if (h->start <= abs) cls = h->cls;
            end = e < ln.len ? e : ln.len;
        }
        if (s[i] == '\t') {
            x = advance(ls, s + i, 1, x, x0);
            ++i;
            continue;
        }
        u32 j = i;
        while (j < end && s[j] != '\t') ++j;
        if (j == i) j = i + 1;
        dl->AddText(ls.font, ls.size, ImVec2(x, ty), col32(g_pal.syntax[cls < 16 ? cls : 0]), s + i, s + j);
        x += text_width(ls.font, ls.size, s + i, s + j);
        i = j;
    }
}

// ---- rows ----------------------------------------------------------------------------------------------

// Word highlights only help when most of the line stayed: a rewritten line is just a delete + insert.
static bool similar(const Vec<DiffRange>* changed, u32 line_len) {
    u32 n = 0;
    for (u32 i = 0; i < changed->count; ++i) n += changed->data[i].len;
    return line_len && n * 10 <= line_len * 6;
}

static void gutter_no(ImDrawList* dl, const LineStyle& ls, f32 right, f32 y, f32 row_h, u32 line) {
    if (line == DR_NONE) return;
    char n[16];
    snprintf(n, sizeof(n), "%u", line + 1);
    const f32 w = text_width(ls.font, ls.size, n, nullptr);
    dl->AddText(ls.font, ls.size, ImVec2(right - w, y + px((row_h - ls.size) * 0.5f)), col32(g_pal.on_surface_variant, 0.75f), n);
}

static ImU32 bg_for(u8 side_kind, bool strong) {     // DIFF_DELETE / DIFF_INSERT
    const bool dark = theme_is_dark();
    const ImVec4 base = side_kind == DIFF_DELETE ? g_pal.error : g_pal.ok;
    return col32(theme_mix(g_pal.surface, base, strong ? (dark ? 0.38f : 0.28f) : (dark ? 0.16f : 0.11f)));
}

void changes_diff_draw(const ChangeFile* f, bool split, f32 height) {
    if (f->binary || f->too_big) {
        ImGui::TextDisabled(f->binary ? "Binary file: no text diff." : "File too large to diff.");
        return;
    }
    if (!f->existed || !f->exists) split = false;
    rebuild(f, split);
    DiffCache* d = &s_diff;
    const f32 fs = ImGui::GetFontSize();
    LineStyle ls = { g_fonts.mono, px(fs * 0.9f), 0.0f };
    ls.space_w = text_width(ls.font, ls.size, " ", nullptr);
    const f32 row_h = px(ls.size * 1.45f);
    if (!d->rows.count) {
        ImGui::TextDisabled("No differences.");
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.code_bg);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool visible = ImGui::BeginChild("##diff", ImVec2(0, height), ImGuiChildFlags_Borders);
    ImGui::PopStyleVar();       // taken at Begin; popped so tooltips inside keep their padding
    if (visible) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        char digits[16];
        snprintf(digits, sizeof(digits), "%u", d->max_line + 1);
        const f32 num_w = px(text_width(ls.font, ls.size, digits, nullptr) + ls.space_w * 2);
        const f32 w = ImGui::GetContentRegionAvail().x;
        const f32 x_left = ImGui::GetCursorScreenPos().x;
        const f32 clip_r = x_left + w;
        const char* a_text = f->before ? f->before : "";
        const char* b_text = f->after ? f->after : "";
        ImGuiListClipper clip;
        clip.Begin((int)d->rows.count, row_h);
        while (clip.Step()) {
            for (int ri = clip.DisplayStart; ri < clip.DisplayEnd; ++ri) {
                const DiffRow* r = &d->rows.data[ri];
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::Dummy(ImVec2(w, row_h));
                if (r->kind == DR_HUNK) {
                    char label[96];
                    diff_hunk_label(&d->r, r->hunk, label, sizeof(label));
                    dl->AddRectFilled(p, ImVec2(clip_r, p.y + row_h), col32(theme_mix(g_pal.surface, g_pal.primary, 0.08f)));
                    dl->AddText(ls.font, ls.size, ImVec2(p.x + ls.space_w, p.y + px((row_h - ls.size) * 0.5f)), col32(g_pal.on_surface_variant), label);
                    continue;
                }
                // Word ranges for a changed pair.
                const Vec<DiffRange>* wa = nullptr;
                const Vec<DiffRange>* wb = nullptr;
                u32 pa = r->a, pb = r->b;
                if (!split && r->pair != DR_NONE) {
                    const DiffRow* o = &d->rows.data[r->pair];
                    if (r->kind == DR_DELETE) pb = o->b;
                    else pa = o->a;
                }
                if ((r->kind == DR_CHANGE || r->pair != DR_NONE) && pa != DR_NONE && pb != DR_NONE && pa < d->r.a.count && pb < d->r.b.count) {
                    s_wa.count = s_wb.count = 0;
                    const DiffLine la = d->r.a.data[pa], lb = d->r.b.data[pb];
                    if (diff_words(a_text + la.off, la.len, b_text + lb.off, lb.len, &s_wa, &s_wb) && similar(&s_wa, la.len) && similar(&s_wb, lb.len)) {
                        wa = &s_wa;
                        wb = &s_wb;
                    }
                }
                if (!split) {
                    const f32 gx = p.x + num_w * 2;
                    ImU32 bg = 0;
                    const char* sign = " ";
                    if (r->kind == DR_DELETE) { bg = bg_for(DIFF_DELETE, false); sign = "-"; }
                    if (r->kind == DR_INSERT) { bg = bg_for(DIFF_INSERT, false); sign = "+"; }
                    if (bg) dl->AddRectFilled(p, ImVec2(clip_r, p.y + row_h), bg);
                    gutter_no(dl, ls, p.x + num_w - ls.space_w, p.y, row_h, r->a);
                    gutter_no(dl, ls, p.x + num_w * 2 - ls.space_w, p.y, row_h, r->b);
                    dl->AddText(ls.font, ls.size, ImVec2(gx, p.y + px((row_h - ls.size) * 0.5f)), col32(g_pal.on_surface_variant), sign);
                    const ImVec2 tp(gx + ls.space_w * 2, p.y);
                    if (r->kind == DR_INSERT) draw_line(dl, ls, tp, clip_r, row_h, b_text, d->r.b.data[r->b], &d->hl_b, wb, bg_for(DIFF_INSERT, true));
                    else draw_line(dl, ls, tp, clip_r, row_h, a_text, d->r.a.data[r->a], &d->hl_a, r->kind == DR_DELETE ? wa : nullptr, bg_for(DIFF_DELETE, true));
                    continue;
                }
                // Side by side: left = before, right = after.
                const f32 half = px((w - 1) * 0.5f);
                const f32 rx = p.x + half + 1;
                if (r->a != DR_NONE && r->kind != DR_EQUAL) dl->AddRectFilled(p, ImVec2(p.x + half, p.y + row_h), bg_for(DIFF_DELETE, false));
                if (r->b != DR_NONE && r->kind != DR_EQUAL) dl->AddRectFilled(ImVec2(rx, p.y), ImVec2(clip_r, p.y + row_h), bg_for(DIFF_INSERT, false));
                if (r->a == DR_NONE) dl->AddRectFilled(p, ImVec2(p.x + half, p.y + row_h), col32(g_pal.on_surface, 0.03f));
                if (r->b == DR_NONE) dl->AddRectFilled(ImVec2(rx, p.y), ImVec2(clip_r, p.y + row_h), col32(g_pal.on_surface, 0.03f));
                dl->AddLine(ImVec2(p.x + half, p.y), ImVec2(p.x + half, p.y + row_h), col32(g_pal.outline_variant));
                if (r->a != DR_NONE) {
                    gutter_no(dl, ls, p.x + num_w - ls.space_w, p.y, row_h, r->a);
                    dl->PushClipRect(ImVec2(p.x, p.y), ImVec2(p.x + half - 2, p.y + row_h), true);
                    draw_line(dl, ls, ImVec2(p.x + num_w, p.y), p.x + half, row_h, a_text, d->r.a.data[r->a], &d->hl_a, wa, bg_for(DIFF_DELETE, true));
                    dl->PopClipRect();
                }
                if (r->b != DR_NONE) {
                    gutter_no(dl, ls, rx + num_w - ls.space_w, p.y, row_h, r->b);
                    draw_line(dl, ls, ImVec2(rx + num_w, p.y), clip_r, row_h, b_text, d->r.b.data[r->b], &d->hl_b, wb, bg_for(DIFF_INSERT, true));
                }
            }
        }
        clip.End();
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}
