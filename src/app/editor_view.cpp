// Custom VS Code-style ImGui text/markdown editor view (app/editor_view.h).
// Renders toolbar, optional disk-conflict banner, Raw / Preview / Split panes, virtualized monospace canvas with
// syntax highlighting + word wrap + Vim/VS Code input, Find/Replace & Go-to-Line overlays, and status bar.
#include "app/editor_view.h"
#include "app/md_flow.h"
#include "app/md_render.h"
#include "app/icons.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "zc/wake.h"
#include "imgui_internal.h"
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

struct SbDrag {
    ImGuiID id;
    f32 grab;
};

struct RawMetrics {
    ImFont* font;
    ImFontBaked* baked;
    f32 font_sz;
    f32 space_w;
    f32 line_h;
    u32 tab_w;
    f32 gutter_w;
    f32 text_pad_l;
    f32 text_pad_r;
    f32 text_pad_t;
    f32 avail_text_w;
};

struct RawLayoutResult {
    bool scroll_changed;
    bool edited;
};

}  // namespace

static u64 s_next_md_key = 1;
static SbDrag s_sb_drag = {};
static u64 s_last_copied_hash = 0;

static f32 S(f32 v) {
    const f32 sc = ImGui::GetStyle().FontScaleDpi;
    return floorf(v * (sc > 0.0f ? sc : theme_scale()) + 0.5f);
}
static ImFont* mono_font() { return g_fonts.mono ? g_fonts.mono : ImGui::GetFont(); }

static u64 fnv1a_bytes(const char* s, u32 n) {
    u64 h = 14695981039346656037ull;
    for (u32 i = 0; i < n; ++i) h = (h ^ (u8)s[i]) * 1099511628211ull;
    return h;
}

static u64 alloc_md_cache_key() {
    const u64 id = s_next_md_key++;
    return 0xED17000000000000ull + (id << 24);
}

// ---- Lifecycle ---------------------------------------------------------------------------------------------

void editor_tab_init(EditorTab* t) {
    if (!t) return;
    *t = {};
    text_buf_init(&t->buf, 4);
    vim_init(&t->vim);
    t->search.current = -1;
    t->split_ratio = 0.5f;
    t->hl_gen = 0xFFFFFFFFFFFFFFFFull;
    t->hl_cached_lang = 0xFFu;
    t->wrap_gen = 0xFFFFFFFFFFFFFFFFull;
    t->blink_t = timer_now();
    t->focus_editor = true;
    t->sync_need_init = true;
    t->md_cache_key = alloc_md_cache_key();
}

void editor_tab_free(EditorTab* t) {
    if (!t) return;
    text_buf_free(&t->buf);
    vim_free(&t->vim);
    text_search_free(&t->search);
    vec_free(&t->hl_spans);
    vec_free(&t->hl_line_first);
    vec_free(&t->wrap_line);
    vec_free(&t->wrap_start);
    vec_free(&t->wrap_end);
    vec_free(&t->line_first_vrow);
    vec_free(&t->md_anchors);
    vec_free(&t->sync_pts);
    *t = {};
}

void editor_tab_set_toast(EditorTab* t, const char* msg, f64 duration_s) {
    if (!t) return;
    if (!msg || !msg[0]) {
        t->toast[0] = 0;
        t->toast_until = 0.0;
        return;
    }
    str_copy(t->toast, sizeof(t->toast), msg);
    t->toast_until = timer_now() + duration_s;
    app_wake_in(duration_s + 0.05);
}

void editor_tab_goto_line(EditorTab* t, u32 one_based_line) {
    if (!t) return;
    text_buf_goto_line(&t->buf, one_based_line);
    if (t->vim.mode == VIM_VISUAL || t->vim.mode == VIM_VISUAL_LINE) vim_sync_selection(&t->vim, &t->buf);
    t->scroll_to_cursor = true;
    t->blink_t = timer_now();
}

// ---- Highlight & Wrap Caches -------------------------------------------------------------------------------

static f32 char_advance(ImFontBaked* baked, f32 space_w, u32 tab_w, const char* text, u32 len, u32 off, f32 cur_x, u32* out_next) {
    const u8 b = (u8)text[off];
    if (b == '\t') {
        if (out_next) *out_next = off + 1;
        const f32 tab_px = space_w * (f32)tab_w;
        return tab_px > 0.0f ? (floorf(cur_x / tab_px) + 1.0f) * tab_px - cur_x : space_w * 4.0f;
    }
    if (b < 0x80u) {
        if (out_next) *out_next = off + 1;
        return baked->GetCharAdvance((ImWchar)b);
    }
    unsigned int cp = 0;
    const int n = ImTextCharFromUtf8(&cp, text + off, text + len);
    if (out_next) *out_next = off + (n > 0 ? (u32)n : 1u);
    return baked->GetCharAdvance((ImWchar)cp);
}

static f32 measure_row_x(const RawMetrics& m, const char* text, u32 row_start, u32 stop_off) {
    f32 x = 0.0f;
    u32 i = row_start;
    while (i < stop_off) {
        u32 next = i + 1;
        x += char_advance(m.baked, m.space_w, m.tab_w, text, stop_off, i, x, &next);
        i = next;
    }
    return x;
}

static void ensure_hl_cache(EditorTab* t) {
    if (t->hl_gen == t->buf.edit_gen && t->hl_cached_lang == t->hl_lang) return;
    t->hl_spans.count = 0;
    t->hl_line_first.count = 0;
    const char* text = text_buf_cstr(&t->buf);
    if (t->hl_lang != HL_NONE && t->buf.text.count > 0) {
        hl_tokenize(t->hl_lang, text, t->buf.text.count, &t->hl_spans);
    }
    const u32 lc = text_buf_line_count(&t->buf);
    if (vec_reserve(&t->hl_line_first, lc)) {
        t->hl_line_first.count = lc;
        u32 sp = 0;
        for (u32 ln = 0; ln < lc; ++ln) {
            const u32 ls = text_buf_line_start(&t->buf, ln);
            while (sp < t->hl_spans.count && t->hl_spans.data[sp].start + t->hl_spans.data[sp].len <= ls) ++sp;
            t->hl_line_first.data[ln] = sp;
        }
    }
    t->hl_gen = t->buf.edit_gen;
    t->hl_cached_lang = t->hl_lang;
}

static void ensure_wrap_cache(EditorTab* t, const RawMetrics& m) {
    if (!t->word_wrap) return;
    const f32 max_w = m.avail_text_w > m.space_w * 4.0f ? m.avail_text_w : m.space_w * 4.0f;
    if (t->wrap_gen == t->buf.edit_gen && fabsf(t->wrap_width - max_w) < 0.5f &&
        fabsf(t->wrap_font_sz - m.font_sz) < 0.05f && t->wrap_line.count > 0) {
        return;
    }
    t->wrap_line.count = 0;
    t->wrap_start.count = 0;
    t->wrap_end.count = 0;
    t->line_first_vrow.count = 0;

    const char* text = text_buf_cstr(&t->buf);
    const u32 lc = text_buf_line_count(&t->buf);
    vec_reserve(&t->line_first_vrow, lc);
    vec_reserve(&t->wrap_line, lc);
    vec_reserve(&t->wrap_start, lc);
    vec_reserve(&t->wrap_end, lc);

    for (u32 ln = 0; ln < lc; ++ln) {
        vec_push(&t->line_first_vrow, t->wrap_line.count);
        const u32 ls = text_buf_line_start(&t->buf, ln);
        const u32 le = text_buf_line_end(&t->buf, ln);
        if (ls >= le) {
            vec_push(&t->wrap_line, ln);
            vec_push(&t->wrap_start, ls);
            vec_push(&t->wrap_end, ls);
            continue;
        }
        u32 pos = ls;
        while (pos < le) {
            u32 i = pos;
            u32 last_break = 0;
            f32 cx = 0.0f;
            bool wrapped = false;
            while (i < le) {
                u32 next_i = i + 1;
                const u8 b = (u8)text[i];
                const f32 adv = char_advance(m.baked, m.space_w, m.tab_w, text, le, i, cx, &next_i);
                if (i > pos && cx + adv > max_w) {
                    const u32 cut = (last_break > pos) ? last_break : i;
                    vec_push(&t->wrap_line, ln);
                    vec_push(&t->wrap_start, pos);
                    vec_push(&t->wrap_end, cut);
                    pos = cut;
                    wrapped = true;
                    break;
                }
                cx += adv;
                if (b == ' ' || b == '\t') last_break = next_i;
                i = next_i;
            }
            if (!wrapped) {
                vec_push(&t->wrap_line, ln);
                vec_push(&t->wrap_start, pos);
                vec_push(&t->wrap_end, le);
                pos = le;
            }
        }
    }
    t->wrap_gen = t->buf.edit_gen;
    t->wrap_width = max_w;
    t->wrap_font_sz = m.font_sz;
}

static u32 vrow_count(const EditorTab* t) {
    if (t->word_wrap && t->wrap_line.count > 0) return t->wrap_line.count;
    return text_buf_line_count(&t->buf);
}

static void vrow_info(const EditorTab* t, u32 vr, u32* out_line, u32* out_start, u32* out_end, bool* out_first) {
    if (t->word_wrap && vr < t->wrap_line.count) {
        const u32 ln = t->wrap_line.data[vr];
        *out_line = ln;
        *out_start = t->wrap_start.data[vr];
        *out_end = t->wrap_end.data[vr];
        *out_first = (vr == 0 || t->wrap_line.data[vr - 1] != ln);
        return;
    }
    const u32 lc = text_buf_line_count(&t->buf);
    const u32 ln = vr < lc ? vr : (lc > 0 ? lc - 1 : 0);
    *out_line = ln;
    *out_start = text_buf_line_start(&t->buf, ln);
    *out_end = text_buf_line_end(&t->buf, ln);
    *out_first = true;
}

static u32 vrow_of_offset(const EditorTab* t, u32 off) {
    const u32 ln = text_buf_line_of(&t->buf, off);
    if (!t->word_wrap || ln >= t->line_first_vrow.count) return ln;
    u32 vr = t->line_first_vrow.data[ln];
    while (vr + 1 < t->wrap_line.count && t->wrap_line.data[vr + 1] == ln && off >= t->wrap_start.data[vr + 1]) {
        ++vr;
    }
    return vr;
}

// ---- Custom Overlay Scrollbars -----------------------------------------------------------------------------

static bool draw_overlay_vscrollbar(ImDrawList* dl, ImGuiID id, ImRect pane, f32* scroll_y, f32 max_scroll_y,
                                    f32 view_h, bool pane_hovered, bool* out_scrolled) {
    if (max_scroll_y < 1.0f || pane.GetHeight() <= S(24.0f)) return false;
    const ImGuiIO& io = ImGui::GetIO();
    const f32 hit_w = S(12.0f);
    const f32 m = S(2.0f);
    const ImRect track(pane.Max.x - hit_w, pane.Min.y + m, pane.Max.x, pane.Max.y - m);
    const f32 track_len = track.GetHeight();
    const f32 total = view_h + max_scroll_y;
    f32 thumb_len = total > 0.0f ? track_len * view_h / total : track_len;
    const f32 min_len = S(28.0f) < track_len ? S(28.0f) : track_len;
    if (thumb_len < min_len) thumb_len = min_len;

    const f32 frac = ImSaturate(*scroll_y / max_scroll_y);
    const f32 thumb_y0 = track.Min.y + (track_len - thumb_len) * frac;
    const ImRect thumb(track.Min.x, thumb_y0, track.Max.x, thumb_y0 + thumb_len);

    const bool dragging = (s_sb_drag.id == id);
    const bool over_track = track.Contains(io.MousePos) && (pane_hovered || dragging);
    bool consumed = false;

    if (dragging) {
        if (!io.MouseDown[0]) {
            s_sb_drag = {};
        } else {
            const f32 range = track_len - thumb_len;
            const f32 nf = range > 0.0f ? ImSaturate((io.MousePos.y - s_sb_drag.grab - track.Min.y) / range) : 0.0f;
            *scroll_y = floorf(nf * max_scroll_y + 0.5f);
            if (out_scrolled) *out_scrolled = true;
            consumed = true;
        }
    } else if (over_track && io.MouseClicked[0] && s_sb_drag.id == 0) {
        const bool on_thumb = io.MousePos.y >= thumb.Min.y && io.MousePos.y <= thumb.Max.y;
        s_sb_drag = { id, on_thumb ? (io.MousePos.y - thumb.Min.y) : (thumb_len * 0.5f) };
        const f32 range = track_len - thumb_len;
        const f32 nf = range > 0.0f ? ImSaturate((io.MousePos.y - s_sb_drag.grab - track.Min.y) / range) : 0.0f;
        *scroll_y = floorf(nf * max_scroll_y + 0.5f);
        if (out_scrolled) *out_scrolled = true;
        consumed = true;
    }

    const bool active_bar = dragging || over_track;
    const f32 alpha = ui_scroll_fade(id, pane_hovered || active_bar || (out_scrolled && *out_scrolled));
    if (alpha > 0.0f) {
        const f32 th = ui_scrollbar_thickness(active_bar);
        const f32 edge = pane.Max.x - m;
        const f32 nf = ImSaturate(*scroll_y / max_scroll_y);
        const f32 ty = track.Min.y + (track_len - thumb_len) * nf;
        if (active_bar) {
            ImVec4 tc = ImGui::GetStyle().Colors[ImGuiCol_ScrollbarGrab];
            tc.w *= 0.35f * alpha;
            dl->AddRectFilled(ImVec2(edge - th, track.Min.y), ImVec2(edge, track.Max.y), ImGui::ColorConvertFloat4ToU32(tc), th * 0.5f);
        }
        ImVec4 c = ImGui::GetStyle().Colors[dragging ? ImGuiCol_ScrollbarGrabActive : active_bar ? ImGuiCol_ScrollbarGrabHovered : ImGuiCol_ScrollbarGrab];
        c.w *= alpha;
        dl->AddRectFilled(ImVec2(edge - th, ty), ImVec2(edge, ty + thumb_len), ImGui::ColorConvertFloat4ToU32(c), th * 0.5f);
    }
    return consumed || over_track;
}

static bool draw_overlay_hscrollbar(ImDrawList* dl, ImGuiID id, ImRect pane, f32 left_x, f32* scroll_x, f32 max_scroll_x,
                                    f32 view_w, bool pane_hovered) {
    if (max_scroll_x < 1.0f || pane.Max.x - left_x <= S(36.0f)) return false;
    const ImGuiIO& io = ImGui::GetIO();
    const f32 hit_h = S(12.0f);
    const f32 m = S(2.0f);
    const ImRect track(left_x + m, pane.Max.y - hit_h, pane.Max.x - S(12.0f), pane.Max.y);
    const f32 track_len = track.GetWidth();
    const f32 total = view_w + max_scroll_x;
    f32 thumb_len = total > 0.0f ? track_len * view_w / total : track_len;
    const f32 min_len = S(28.0f) < track_len ? S(28.0f) : track_len;
    if (thumb_len < min_len) thumb_len = min_len;

    const f32 frac = ImSaturate(*scroll_x / max_scroll_x);
    const f32 thumb_x0 = track.Min.x + (track_len - thumb_len) * frac;
    const ImRect thumb(thumb_x0, track.Min.y, thumb_x0 + thumb_len, track.Max.y);

    const bool dragging = (s_sb_drag.id == id);
    const bool over_track = track.Contains(io.MousePos) && (pane_hovered || dragging);
    bool consumed = false;

    if (dragging) {
        if (!io.MouseDown[0]) {
            s_sb_drag = {};
        } else {
            const f32 range = track_len - thumb_len;
            const f32 nf = range > 0.0f ? ImSaturate((io.MousePos.x - s_sb_drag.grab - track.Min.x) / range) : 0.0f;
            *scroll_x = floorf(nf * max_scroll_x + 0.5f);
            consumed = true;
        }
    } else if (over_track && io.MouseClicked[0] && s_sb_drag.id == 0) {
        const bool on_thumb = io.MousePos.x >= thumb.Min.x && io.MousePos.x <= thumb.Max.x;
        s_sb_drag = { id, on_thumb ? (io.MousePos.x - thumb.Min.x) : (thumb_len * 0.5f) };
        const f32 range = track_len - thumb_len;
        const f32 nf = range > 0.0f ? ImSaturate((io.MousePos.x - s_sb_drag.grab - track.Min.x) / range) : 0.0f;
        *scroll_x = floorf(nf * max_scroll_x + 0.5f);
        consumed = true;
    }

    const bool active_bar = dragging || over_track;
    const f32 alpha = ui_scroll_fade(id, pane_hovered || active_bar);
    if (alpha > 0.0f) {
        const f32 th = ui_scrollbar_thickness(active_bar);
        const f32 edge = pane.Max.y - m;
        const f32 nf = ImSaturate(*scroll_x / max_scroll_x);
        const f32 tx = track.Min.x + (track_len - thumb_len) * nf;
        if (active_bar) {
            ImVec4 tc = ImGui::GetStyle().Colors[ImGuiCol_ScrollbarGrab];
            tc.w *= 0.35f * alpha;
            dl->AddRectFilled(ImVec2(track.Min.x, edge - th), ImVec2(track.Max.x, edge), ImGui::ColorConvertFloat4ToU32(tc), th * 0.5f);
        }
        ImVec4 c = ImGui::GetStyle().Colors[dragging ? ImGuiCol_ScrollbarGrabActive : active_bar ? ImGuiCol_ScrollbarGrabHovered : ImGuiCol_ScrollbarGrab];
        c.w *= alpha;
        dl->AddRectFilled(ImVec2(tx, edge - th), ImVec2(tx + thumb_len, edge), ImGui::ColorConvertFloat4ToU32(c), th * 0.5f);
    }
    return consumed || over_track;
}

// ---- Selection & Clipboard Helpers -------------------------------------------------------------------------

static bool compute_sel_range(const EditorTab* t, bool vim_enabled, u32* out_a, u32* out_b) {
    const char* text = text_buf_cstr(&t->buf);
    const u32 len = t->buf.text.count;
    if (vim_enabled && t->vim.mode == VIM_VISUAL) {
        const u32 anc = t->vim.visual_anchor <= len ? t->vim.visual_anchor : len;
        const u32 cur = t->buf.cursor <= len ? t->buf.cursor : len;
        const u32 a = anc < cur ? anc : cur;
        u32 b = anc < cur ? cur : anc;
        if (b < len) b = text_utf8_next(text, len, b);
        *out_a = a;
        *out_b = b;
        return b > a;
    }
    if (vim_enabled && t->vim.mode == VIM_VISUAL_LINE) {
        u32 la = text_buf_line_of(&t->buf, t->vim.visual_anchor);
        u32 lb = text_buf_line_of(&t->buf, t->buf.cursor);
        if (la > lb) {
            const u32 tmp = la;
            la = lb;
            lb = tmp;
        }
        *out_a = text_buf_line_start(&t->buf, la);
        *out_b = text_buf_line_end_incl_nl(&t->buf, lb);
        return true;
    }
    return text_buf_sel_range(&t->buf, out_a, out_b);
}

static void prefill_find_from_selection(EditorTab* t, bool vim_enabled) {
    u32 a = 0, b = 0;
    if (!compute_sel_range(t, vim_enabled, &a, &b) || b <= a) return;
    const u32 n = b - a;
    if (n == 0 || n >= sizeof(t->find_buf) - 1 || n > 128u) return;
    const char* s = text_buf_cstr(&t->buf) + a;
    for (u32 i = 0; i < n; ++i) {
        if (s[i] == '\n' || s[i] == '\r') return;
    }
    memcpy(t->find_buf, s, n);
    t->find_buf[n] = 0;
}

static void do_copy(EditorTab* t, bool vim_enabled) {
    if (vim_enabled && (t->vim.mode == VIM_VISUAL || t->vim.mode == VIM_VISUAL_LINE)) {
        u32 a = 0, b = 0;
        if (compute_sel_range(t, true, &a, &b) && b > a) {
            Vec<char> tmp = {};
            if (vec_append(&tmp, text_buf_cstr(&t->buf) + a, b - a) && vec_push(&tmp, '\0')) {
                ImGui::SetClipboardText(tmp.data);
                s_last_copied_hash = fnv1a_bytes(tmp.data, b - a);
                t->copied_whole_line = (t->vim.mode == VIM_VISUAL_LINE);
            }
            vec_free(&tmp);
        }
        return;
    }
    Vec<char> tmp = {};
    bool whole_line = false;
    if (text_buf_copy_text(&t->buf, &tmp, &whole_line)) {
        const u32 n = tmp.count;
        if (vec_push(&tmp, '\0')) {
            ImGui::SetClipboardText(tmp.data);
            s_last_copied_hash = fnv1a_bytes(tmp.data, n);
            t->copied_whole_line = whole_line;
        }
    }
    vec_free(&tmp);
}

static void do_cut(EditorTab* t) {
    Vec<char> tmp = {};
    bool whole_line = false;
    if (text_buf_cut_text(&t->buf, &tmp, &whole_line)) {
        const u32 n = tmp.count;
        if (vec_push(&tmp, '\0')) {
            ImGui::SetClipboardText(tmp.data);
            s_last_copied_hash = fnv1a_bytes(tmp.data, n);
            t->copied_whole_line = whole_line;
        }
    }
    vec_free(&tmp);
}

static void do_paste(EditorTab* t) {
    const char* clip = ImGui::GetClipboardText();
    if (!clip || !clip[0]) return;
    const u32 len = (u32)strlen(clip);
    const bool whole = t->copied_whole_line && (fnv1a_bytes(clip, len) == s_last_copied_hash);
    text_buf_paste_text(&t->buf, clip, len, whole);
}

// ---- Toolbar & Disk Conflict Banner ------------------------------------------------------------------------

static bool draw_pill_toggle(const char* id, const char* label, bool active, const char* tip) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 h = ImGui::GetFrameHeight();
    const f32 tw = ImGui::CalcTextSize(label).x;
    const f32 w = floorf(tw + st.FramePadding.x * 2.0f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    if (tip) theme_help(tip);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(p.x + w, p.y + h);
    if (active) {
        dl->AddRectFilled(p, b, col32(held ? theme_pressed(g_pal.primary_container) : hov ? theme_hover(g_pal.primary_container) : g_pal.primary_container), st.FrameRounding);
    } else if (hov || held) {
        dl->AddRectFilled(p, b, col32(g_pal.on_surface, held ? 0.12f : 0.06f), st.FrameRounding);
    }
    const ImU32 fg = col32(active ? g_pal.on_primary_container : hov ? g_pal.on_surface : g_pal.on_surface_variant);
    const f32 ty = floorf(p.y + (h - ImGui::GetFontSize()) * 0.5f);
    dl->AddText(ImVec2(floorf(p.x + (w - tw) * 0.5f), ty), fg, label);
    return clicked;
}

static void draw_toolbar(EditorTab* t, bool vim_enabled, EditorViewActions* out, f32 width) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 bar_h = floorf(ImGui::GetFrameHeight() + S(10.0f));
    const ImVec2 bar_pos = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(bar_pos, ImVec2(bar_pos.x + width, bar_pos.y + bar_h), col32(g_pal.page));
    dl->AddLine(ImVec2(bar_pos.x, bar_pos.y + bar_h - 1.0f), ImVec2(bar_pos.x + width, bar_pos.y + bar_h - 1.0f), col32(g_pal.outline_variant));

    const f32 pad_x = S(8.0f);
    const f32 btn_h = ImGui::GetFrameHeight();
    const f32 y = floorf(bar_pos.y + (bar_h - btn_h) * 0.5f);
    const f32 gap = S(4.0f);

    // Left controls: Save, Reload, Find
    f32 lx = bar_pos.x + pad_x;
    ImGui::SetCursorScreenPos(ImVec2(lx, y));
    const bool dirty = text_buf_dirty(&t->buf);
    ImGui::BeginDisabled(!dirty);
    if (ui_button(ICON_CHECK " Save##ed_save", dirty ? UI_BTN_FILLED : UI_BTN_TONAL)) {
        out->save = true;
        t->focus_editor = true;
    }
    ImGui::EndDisabled();
    theme_help("Save (Ctrl+S)");
    lx = ImGui::GetItemRectMax().x + gap;

    ImGui::SetCursorScreenPos(ImVec2(lx, y));
    if (ui_icon_button("##ed_reload", ICON_REFRESH, "Reload from disk", btn_h)) {
        out->reload = true;
        t->focus_editor = true;
    }
    lx = ImGui::GetItemRectMax().x + gap;

    ImGui::SetCursorScreenPos(ImVec2(lx, y));
    if (ui_icon_button("##ed_find_btn", ICON_SEARCH, "Find (Ctrl+F)", btn_h, t->find_open)) {
        if (t->find_open) {
            t->find_open = false;
            t->focus_editor = true;
        } else {
            if (t->is_markdown && t->md_mode == ED_MD_PREVIEW) t->md_mode = ED_MD_RAW;
            prefill_find_from_selection(t, vim_enabled);
            t->find_open = true;
            t->find_focus = true;
        }
    }
    const f32 left_end = ImGui::GetItemRectMax().x;

    // Measure right controls so we can right-align them cleanly
    const f32 wrap_w = floorf(ImGui::CalcTextSize("Wrap").x + st.FramePadding.x * 2.0f);
    const f32 vim_w = floorf(ImGui::CalcTextSize("Vim").x + st.FramePadding.x * 2.0f);
    const f32 right_total = wrap_w + gap + vim_w + gap + btn_h + gap + btn_h;
    f32 rx = bar_pos.x + width - pad_x - right_total;
    if (rx < left_end + S(8.0f)) rx = left_end + S(8.0f);

    // Center segmented control for Markdown files: Raw | Split | Preview
    if (t->is_markdown) {
        static const char* const SEG_LABELS[3] = { "Raw", "Split", "Preview" };
        static const u8 SEG_MODES[3] = { ED_MD_RAW, ED_MD_SPLIT, ED_MD_PREVIEW };
        f32 seg_w[3];
        f32 total_seg_w = 0.0f;
        for (int i = 0; i < 3; ++i) {
            seg_w[i] = floorf(ImGui::CalcTextSize(SEG_LABELS[i]).x + S(16.0f));
            total_seg_w += seg_w[i];
        }
        const f32 avail_mid = rx - left_end - S(16.0f);
        if (avail_mid >= total_seg_w) {
            f32 cx = floorf(bar_pos.x + (width - total_seg_w) * 0.5f);
            if (cx < left_end + S(8.0f)) cx = left_end + S(8.0f);
            if (cx + total_seg_w > rx - S(8.0f)) cx = rx - S(8.0f) - total_seg_w;

            const ImVec2 seg_min(cx, y);
            const ImVec2 seg_max(cx + total_seg_w, y + btn_h);
            dl->AddRectFilled(seg_min, seg_max, col32(g_pal.container), st.FrameRounding);
            dl->AddRect(seg_min, seg_max, col32(g_pal.outline_variant), st.FrameRounding);

            f32 sx = cx;
            for (int i = 0; i < 3; ++i) {
                char seg_id[24];
                snprintf(seg_id, sizeof(seg_id), "##ed_md_%d", i);
                ImGui::SetCursorScreenPos(ImVec2(sx, y));
                const bool pressed = ImGui::InvisibleButton(seg_id, ImVec2(seg_w[i], btn_h));
                const bool hov = ImGui::IsItemHovered();
                const bool active = (t->md_mode == SEG_MODES[i]);
                if (active) {
                    const ImDrawFlags rflags = (i == 0) ? ImDrawFlags_RoundLeft :
                                               (i == 2) ? ImDrawFlags_RoundRight : ImDrawFlags_RoundNone;
                    dl->AddRectFilled(ImVec2(sx + 1.0f, y + 1.0f), ImVec2(sx + seg_w[i] - 1.0f, y + btn_h - 1.0f),
                                      col32(g_pal.primary_container), st.FrameRounding > 1.0f ? st.FrameRounding - 1.0f : 0.0f, rflags);
                } else if (hov) {
                    dl->AddRectFilled(ImVec2(sx + 1.0f, y + 1.0f), ImVec2(sx + seg_w[i] - 1.0f, y + btn_h - 1.0f),
                                      col32(g_pal.on_surface, 0.06f));
                }
                const ImVec2 ts = ImGui::CalcTextSize(SEG_LABELS[i]);
                const ImU32 fg = col32(active ? g_pal.on_primary_container : hov ? g_pal.on_surface : g_pal.on_surface_variant);
                dl->AddText(ImVec2(floorf(sx + (seg_w[i] - ts.x) * 0.5f), floorf(y + (btn_h - ts.y) * 0.5f)), fg, SEG_LABELS[i]);
                if (pressed && t->md_mode != SEG_MODES[i]) {
                    t->md_mode = SEG_MODES[i];
                    g_config.editor_md_mode = SEG_MODES[i];
                    out->md_mode_changed = true;
                    if (SEG_MODES[i] == ED_MD_SPLIT) t->sync_need_init = true;
                    if (SEG_MODES[i] != ED_MD_PREVIEW) t->focus_editor = true;
                }
                sx += seg_w[i];
            }
        }
    }

    // Right controls: Wrap, Vim, Open externally, Show in Explorer
    ImGui::SetCursorScreenPos(ImVec2(rx, y));
    if (draw_pill_toggle("##ed_wrap", "Wrap", t->word_wrap, "Toggle word wrap (Alt+Z)")) {
        t->word_wrap = !t->word_wrap;
        out->wrap_toggled = true;
        t->scroll_to_cursor = true;
        t->sync_need_init = true;
        t->focus_editor = true;
    }
    rx += wrap_w + gap;

    ImGui::SetCursorScreenPos(ImVec2(rx, y));
    if (draw_pill_toggle("##ed_vim", "Vim", vim_enabled, "Toggle Vim keybindings (saved)")) {
        out->vim_toggled = true;
        t->focus_editor = true;
    }
    rx += vim_w + gap;

    ImGui::SetCursorScreenPos(ImVec2(rx, y));
    if (ui_icon_button("##ed_ext", ICON_OPEN_NEW, "Open in external default app", btn_h)) {
        out->open_external = true;
    }
    rx += btn_h + gap;

    ImGui::SetCursorScreenPos(ImVec2(rx, y));
    if (ui_icon_button("##ed_exp", ICON_FOLDER, "Show in Explorer", btn_h)) {
        out->show_in_explorer = true;
    }

    ImGui::SetCursorScreenPos(ImVec2(bar_pos.x, bar_pos.y + bar_h));
}

static void draw_conflict_banner(EditorTab* t, EditorViewActions* out, f32 width) {
    if (!t->disk_conflict) return;
    const f32 btn_h = ImGui::GetFrameHeight();
    const f32 bar_h = floorf(btn_h + S(10.0f));
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const ImVec4 bg = theme_mix(g_pal.surface, g_pal.warn, theme_is_dark() ? 0.18f : 0.12f);
    dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + bar_h), col32(bg));
    dl->AddLine(ImVec2(pos.x, pos.y + bar_h - 1.0f), ImVec2(pos.x + width, pos.y + bar_h - 1.0f), col32(g_pal.warn, 0.35f));

    const f32 fs = ImGui::GetFontSize();
    const f32 mid_y = pos.y + bar_h * 0.5f;
    f32 x = pos.x + S(12.0f);
    ui_icon(dl, ImVec2(x + fs * 0.5f, mid_y), ICON_WARNING, fs, col32(g_pal.warn));
    x += fs + S(8.0f);
    dl->AddText(ImVec2(x, floorf(mid_y - fs * 0.5f)), col32(g_pal.on_surface), "This file changed on disk.");

    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 w1 = floorf(ImGui::CalcTextSize("Reload from disk").x + st.FramePadding.x * 2.0f);
    const f32 w2 = floorf(ImGui::CalcTextSize("Keep my edits").x + st.FramePadding.x * 2.0f);
    const f32 gap = S(6.0f);
    const f32 bx = pos.x + width - S(10.0f) - w1 - gap - w2;
    const f32 by = floorf(pos.y + (bar_h - btn_h) * 0.5f);

    ImGui::SetCursorScreenPos(ImVec2(bx, by));
    if (ui_button("Reload from disk##ed_conf_reload", UI_BTN_TONAL)) {
        out->reload = true;
        t->focus_editor = true;
    }
    ImGui::SetCursorScreenPos(ImVec2(bx + w1 + gap, by));
    if (ui_button("Keep my edits##ed_conf_keep", UI_BTN_TEXT)) {
        t->disk_conflict = false;
        t->focus_editor = true;
    }

    ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + bar_h));
}

// ---- Global Shortcuts --------------------------------------------------------------------------------------

static bool handle_global_shortcuts(EditorTab* t, bool vim_enabled, EditorViewActions* out) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool ctrl = io.KeyCtrl;
    const bool shift = io.KeyShift;
    const bool alt = io.KeyAlt;

    if (ctrl && !alt) {
        if (!shift && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
            out->save = true;
            return true;
        }
        if (!shift && ImGui::IsKeyPressed(ImGuiKey_W, false)) {
            out->close_tab = true;
            return true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
            if (shift) out->prev_tab = true;
            else out->next_tab = true;
            return true;
        }
        if (!shift && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
            if (t->is_markdown && t->md_mode == ED_MD_PREVIEW) t->md_mode = ED_MD_RAW;
            prefill_find_from_selection(t, vim_enabled);
            t->find_open = true;
            t->find_focus = true;
            return true;
        }
        if (!shift && ImGui::IsKeyPressed(ImGuiKey_H, false)) {
            if (t->is_markdown && t->md_mode == ED_MD_PREVIEW) t->md_mode = ED_MD_RAW;
            prefill_find_from_selection(t, vim_enabled);
            t->find_open = true;
            t->replace_open = true;
            t->find_focus = true;
            return true;
        }
        if (!shift && ImGui::IsKeyPressed(ImGuiKey_G, false)) {
            if (t->is_markdown && t->md_mode == ED_MD_PREVIEW) t->md_mode = ED_MD_RAW;
            t->goto_open = true;
            t->goto_focus = true;
            return true;
        }
        if (t->is_markdown && shift && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
            t->md_mode = (t->md_mode == ED_MD_PREVIEW) ? ED_MD_RAW : ED_MD_PREVIEW;
            g_config.editor_md_mode = t->md_mode;
            out->md_mode_changed = true;
            if (t->md_mode != ED_MD_PREVIEW) t->focus_editor = true;
            return true;
        }
        if (t->is_markdown && !shift && ImGui::IsKeyPressed(ImGuiKey_K, false)) {
            t->md_mode = (t->md_mode == ED_MD_SPLIT) ? ED_MD_RAW : ED_MD_SPLIT;
            g_config.editor_md_mode = t->md_mode;
            out->md_mode_changed = true;
            if (t->md_mode == ED_MD_SPLIT) t->sync_need_init = true;
            t->focus_editor = true;
            return true;
        }
    }
    if (alt && !ctrl && !shift) {
        if (t->is_markdown && ImGui::IsKeyPressed(ImGuiKey_M, false)) {
            t->md_mode = (t->md_mode == ED_MD_SPLIT) ? ED_MD_RAW : ED_MD_SPLIT;
            g_config.editor_md_mode = t->md_mode;
            out->md_mode_changed = true;
            if (t->md_mode == ED_MD_SPLIT) t->sync_need_init = true;
            t->focus_editor = true;
            return true;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
            t->word_wrap = !t->word_wrap;
            out->wrap_toggled = true;
            t->scroll_to_cursor = true;
            return true;
        }
    }
    return false;
}

// ---- Canvas Hit Testing & Keyboard Input -------------------------------------------------------------------

static u32 hit_test_canvas(const EditorTab* t, const RawMetrics& m, ImVec2 pane_pos, ImVec2 mouse) {
    const u32 total = vrow_count(t);
    if (total == 0) return 0;
    const f32 rel_y = (mouse.y - (pane_pos.y + m.text_pad_t)) + t->scroll_y;
    i32 vr = (i32)floorf(rel_y / m.line_h);
    if (vr < 0) vr = 0;
    if ((u32)vr >= total) vr = (i32)(total - 1);

    u32 ln = 0, r_start = 0, r_end = 0;
    bool first = false;
    vrow_info(t, (u32)vr, &ln, &r_start, &r_end, &first);

    const f32 text_x0 = pane_pos.x + m.gutter_w + m.text_pad_l;
    const f32 target_x = (mouse.x - text_x0) + t->scroll_x;
    if (target_x <= 0.0f) return r_start;

    const char* text = text_buf_cstr(&t->buf);
    f32 cx = 0.0f;
    u32 i = r_start;
    while (i < r_end) {
        u32 next_i = i + 1;
        const f32 adv = char_advance(m.baked, m.space_w, m.tab_w, text, r_end, i, cx, &next_i);
        if (target_x < cx + adv * 0.5f) return i;
        cx += adv;
        i = next_i;
    }
    return r_end;
}

static bool handle_canvas_keyboard(EditorTab* t, bool vim_enabled, EditorViewActions* out, ImGuiID canvas_id, u32 page_lines) {
    const ImGuiIO& io = ImGui::GetIO();
    const bool ctrl = io.KeyCtrl;
    const bool shift = io.KeyShift;
    const bool alt = io.KeyAlt;

    // Claim ownership of keys that ImGui nav would otherwise consume
    ImGui::SetNextFrameWantCaptureKeyboard(true);
    ImGui::SetKeyOwner(ImGuiKey_Tab, canvas_id, ImGuiInputFlags_LockThisFrame);
    ImGui::SetKeyOwner(ImGuiKey_Escape, canvas_id, ImGuiInputFlags_LockThisFrame);
    ImGui::SetKeyOwner(ImGuiKey_LeftAlt, canvas_id, ImGuiInputFlags_LockThisFrame);
    ImGui::SetKeyOwner(ImGuiKey_RightAlt, canvas_id, ImGuiInputFlags_LockThisFrame);

    auto kp = [&](ImGuiKey k, bool repeat = true) -> bool {
        return ImGui::IsKeyPressed(k, repeat ? ImGuiInputFlags_Repeat : ImGuiInputFlags_None, canvas_id);
    };

    bool any_input = false;

    if (vim_enabled) {
        // OS clipboard integration for Visual Ctrl+C and Insert Ctrl+V
        if (ctrl && !alt && !shift) {
            if (kp(ImGuiKey_C, false) && (t->vim.mode == VIM_VISUAL || t->vim.mode == VIM_VISUAL_LINE)) {
                do_copy(t, true);
                editor_tab_set_toast(t, "Copied to clipboard", 1.5);
                return true;
            }
            if (kp(ImGuiKey_V, true) && t->vim.mode == VIM_INSERT) {
                do_paste(t);
                return true;
            }
        }

        auto send_vim = [&](u16 vkey, u32 cp, bool c, bool s, bool a) {
            VimAction act = {};
            const char* clip = ImGui::GetClipboardText();
            if (vim_handle_input(&t->vim, &t->buf, vkey, cp, c, s, a, page_lines, clip, &act)) {
                any_input = true;
                if (act.kind == VIM_ACT_SAVE) out->save = true;
                else if (act.kind == VIM_ACT_CLOSE) out->close_tab = true;
                else if (act.kind == VIM_ACT_FORCE_CLOSE) out->force_close_tab = true;
                else if (act.kind == VIM_ACT_SAVE_CLOSE) {
                    out->save = true;
                    out->close_tab = true;
                } else if (act.kind == VIM_ACT_CLIP_YANK && t->vim.yank_reg.count > 0) {
                    Vec<char> tmp = {};
                    if (vec_append(&tmp, t->vim.yank_reg.data, t->vim.yank_reg.count) && vec_push(&tmp, '\0')) {
                        ImGui::SetClipboardText(tmp.data);
                        s_last_copied_hash = fnv1a_bytes(tmp.data, t->vim.yank_reg.count);
                        t->copied_whole_line = t->vim.yank_linewise;
                    }
                    vec_free(&tmp);
                } else if (act.kind == VIM_ACT_SET_WRAP) {
                    t->word_wrap = act.flag;
                    out->wrap_toggled = true;
                }
                if (act.msg[0]) editor_tab_set_toast(t, act.msg);
            }
        };

        // Escape in clean Normal mode also dismisses Find bar
        if (kp(ImGuiKey_Escape, false)) {
            if (t->vim.mode == VIM_NORMAL && t->vim.pending_op == 0 && t->vim.pending_prefix == 0 &&
                t->vim.count == 0 && t->find_open) {
                t->find_open = false;
                any_input = true;
            } else {
                send_vim(VKEY_ESC, 0, ctrl, shift, alt);
            }
        }
        if (kp(ImGuiKey_Enter) || kp(ImGuiKey_KeypadEnter)) send_vim(VKEY_ENTER, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_Backspace)) send_vim(VKEY_BACKSPACE, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_Delete)) send_vim(VKEY_DELETE, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_Tab)) send_vim(VKEY_TAB, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_LeftArrow)) send_vim(VKEY_LEFT, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_RightArrow)) send_vim(VKEY_RIGHT, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_UpArrow)) send_vim(VKEY_UP, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_DownArrow)) send_vim(VKEY_DOWN, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_Home)) send_vim(VKEY_HOME, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_End)) send_vim(VKEY_END, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_PageUp)) send_vim(VKEY_PAGEUP, 0, ctrl, shift, alt);
        if (kp(ImGuiKey_PageDown)) send_vim(VKEY_PAGEDOWN, 0, ctrl, shift, alt);

        // Ctrl+<letter> and Ctrl+[ for Vim (Ctrl+S/F/H/G/W already handled in global shortcuts)
        if (ctrl && !alt) {
            for (int k = ImGuiKey_A; k <= ImGuiKey_Z; ++k) {
                if (kp((ImGuiKey)k)) {
                    const u32 ch = (u32)('a' + (k - ImGuiKey_A));
                    send_vim(VKEY_NONE, ch, true, shift, false);
                }
            }
            if (kp(ImGuiKey_LeftBracket, false)) {
                send_vim(VKEY_NONE, '[', true, shift, false);
            }
        }

        // Printable UTF-8 characters (allow AltGr where both ctrl and alt may be down)
        if (!(ctrl && !alt)) {
            for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
                const u32 cp = (u32)io.InputQueueCharacters[i];
                if (cp >= 0x20u && cp != 0x7Fu) {
                    send_vim(VKEY_NONE, cp, false, shift, false);
                }
            }
        }
        return any_input;
    }

    // ---- Standard VS Code keybindings ----
    if (kp(ImGuiKey_Escape, false)) {
        if (t->find_open) {
            t->find_open = false;
            return true;
        }
        if (t->buf.anchor != t->buf.cursor) {
            text_buf_set_cursor(&t->buf, t->buf.cursor, false);
            return true;
        }
    }
    if (kp(ImGuiKey_F3) && t->find_buf[0]) {
        text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
        text_search_step(&t->search, &t->buf, !shift);
        return true;
    }

    if (ctrl && !alt) {
        if (!shift && kp(ImGuiKey_Z)) { text_buf_undo(&t->buf); any_input = true; }
        else if ((!shift && kp(ImGuiKey_Y)) || (shift && kp(ImGuiKey_Z))) { text_buf_redo(&t->buf); any_input = true; }
        else if (!shift && kp(ImGuiKey_A, false)) { text_buf_select_all(&t->buf); any_input = true; }
        else if (!shift && kp(ImGuiKey_C, false)) { do_copy(t, false); any_input = true; }
        else if (!shift && kp(ImGuiKey_X, false)) { do_cut(t); any_input = true; }
        else if (!shift && kp(ImGuiKey_V)) { do_paste(t); any_input = true; }
        else if (!shift && kp(ImGuiKey_D, false)) { text_buf_select_word(&t->buf, t->buf.cursor); any_input = true; }
        else if (shift && kp(ImGuiKey_K)) { text_buf_delete_lines(&t->buf); any_input = true; }
        else if (!shift && kp(ImGuiKey_Slash, false)) {
            if (const char* pfx = editor_line_comment(t->hl_lang)) {
                text_buf_toggle_comment(&t->buf, pfx);
                any_input = true;
            }
        } else if (kp(ImGuiKey_Enter) || kp(ImGuiKey_KeypadEnter)) {
            if (shift) text_buf_insert_line_above(&t->buf);
            else text_buf_insert_line_below(&t->buf);
            any_input = true;
        } else if (kp(ImGuiKey_Backspace)) { text_buf_delete_word_left(&t->buf); any_input = true; }
        else if (kp(ImGuiKey_Delete)) { text_buf_delete_word_right(&t->buf); any_input = true; }
        else if (kp(ImGuiKey_Home)) { text_buf_move_doc_start(&t->buf, shift); any_input = true; }
        else if (kp(ImGuiKey_End)) { text_buf_move_doc_end(&t->buf, shift); any_input = true; }
        else if (kp(ImGuiKey_LeftArrow)) { text_buf_move_word_left(&t->buf, shift); any_input = true; }
        else if (kp(ImGuiKey_RightArrow)) { text_buf_move_word_right(&t->buf, shift); any_input = true; }
        return any_input;
    }

    if (alt && !ctrl) {
        if (kp(ImGuiKey_UpArrow)) { text_buf_move_lines(&t->buf, -1); any_input = true; }
        else if (kp(ImGuiKey_DownArrow)) { text_buf_move_lines(&t->buf, 1); any_input = true; }
        return any_input;
    }

    // Unmodified or Shift-modified keys
    if (kp(ImGuiKey_Tab)) { text_buf_indent(&t->buf, shift); any_input = true; }
    if (kp(ImGuiKey_Enter) || kp(ImGuiKey_KeypadEnter)) { text_buf_insert_newline(&t->buf); any_input = true; }
    if (kp(ImGuiKey_Backspace)) { text_buf_backspace(&t->buf); any_input = true; }
    if (kp(ImGuiKey_Delete)) { text_buf_delete(&t->buf); any_input = true; }
    if (kp(ImGuiKey_LeftArrow)) { text_buf_move_left(&t->buf, shift); any_input = true; }
    if (kp(ImGuiKey_RightArrow)) { text_buf_move_right(&t->buf, shift); any_input = true; }
    if (kp(ImGuiKey_UpArrow)) { text_buf_move_up(&t->buf, shift); any_input = true; }
    if (kp(ImGuiKey_DownArrow)) { text_buf_move_down(&t->buf, shift); any_input = true; }
    if (kp(ImGuiKey_Home)) { text_buf_move_home(&t->buf, shift); any_input = true; }
    if (kp(ImGuiKey_End)) { text_buf_move_end(&t->buf, shift); any_input = true; }
    if (kp(ImGuiKey_PageUp)) { text_buf_move_page(&t->buf, -(i32)page_lines, shift); any_input = true; }
    if (kp(ImGuiKey_PageDown)) { text_buf_move_page(&t->buf, (i32)page_lines, shift); any_input = true; }

    // Printable UTF-8 input
    if (io.InputQueueCharacters.Size > 0) {
        char utf8_batch[256];
        u32 blen = 0;
        for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
            const u32 cp = (u32)io.InputQueueCharacters[i];
            if (cp < 0x20u || cp == 0x7Fu) continue;
            if (cp == '}' || cp == ')' || cp == ']' || cp == '{' || cp == ':') {
                if (blen > 0) {
                    text_buf_insert_text(&t->buf, utf8_batch, blen, TEXT_COAL_INSERT);
                    blen = 0;
                    any_input = true;
                }
                const char ech = (char)cp;
                text_buf_insert_text(&t->buf, &ech, 1u, TEXT_COAL_INSERT);
                any_input = true;
                continue;
            }
            if (blen + 4u >= sizeof(utf8_batch)) {
                text_buf_insert_text(&t->buf, utf8_batch, blen, TEXT_COAL_INSERT);
                blen = 0;
                any_input = true;
            }
            blen += utf8_encode(cp, utf8_batch + blen);
        }
        if (blen > 0) {
            text_buf_insert_text(&t->buf, utf8_batch, blen, TEXT_COAL_INSERT);
            any_input = true;
        }
    }
    return any_input;
}

// ---- Bracket Helper & Max Line Width -----------------------------------------------------------------------

static bool is_bracket_char(char c) {
    return c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}';
}

static f32 estimate_max_line_width(const EditorTab* t, const RawMetrics& m, u32 first_vr, u32 last_vr) {
    const char* text = text_buf_cstr(&t->buf);
    const u32 lc = text_buf_line_count(&t->buf);
    u32 best_ln = 0;
    u32 best_bytes = 0;
    for (u32 ln = 0; ln < lc; ++ln) {
        const u32 ls = text_buf_line_start(&t->buf, ln);
        const u32 le = text_buf_line_end(&t->buf, ln);
        if (le - ls > best_bytes) {
            best_bytes = le - ls;
            best_ln = ln;
        }
    }
    f32 max_w = 0.0f;
    if (best_bytes > 0) {
        max_w = measure_row_x(m, text, text_buf_line_start(&t->buf, best_ln), text_buf_line_end(&t->buf, best_ln));
    }
    for (u32 vr = first_vr; vr < last_vr && vr < lc; ++vr) {
        const f32 w = measure_row_x(m, text, text_buf_line_start(&t->buf, vr), text_buf_line_end(&t->buf, vr));
        if (w > max_w) max_w = w;
    }
    return max_w;
}

// ---- Floating Overlays (Find / Replace & Go to Line) -------------------------------------------------------

static ImRect compute_find_rect(const EditorTab* t, ImVec2 pane_pos, f32 pane_w) {
    const f32 inset = S(10.0f);
    const f32 max_w = pane_w - inset * 2.0f;
    const f32 card_w = S(400.0f) < max_w ? S(400.0f) : (max_w > S(180.0f) ? max_w : S(180.0f));
    const f32 row_h = ImGui::GetFrameHeight();
    const f32 pad = S(8.0f);
    const f32 gap = S(6.0f);
    const f32 card_h = pad * 2.0f + row_h + (t->replace_open ? (gap + row_h) : 0.0f);
    const f32 x = pane_pos.x + pane_w - inset - card_w;
    const f32 y = pane_pos.y + inset;
    return ImRect(x, y, x + card_w, y + card_h);
}

static ImRect compute_goto_rect(ImVec2 pane_pos, f32 pane_w) {
    const f32 inset = S(10.0f);
    const f32 max_w = pane_w - inset * 2.0f;
    const f32 card_w = S(240.0f) < max_w ? S(240.0f) : (max_w > S(140.0f) ? max_w : S(140.0f));
    const f32 card_h = ImGui::GetFrameHeight() + S(16.0f);
    const f32 x = floorf(pane_pos.x + (pane_w - card_w) * 0.5f);
    const f32 y = pane_pos.y + inset;
    return ImRect(x, y, x + card_w, y + card_h);
}

static void draw_find_overlay(EditorTab* t, ImRect card) {
    if (!t->find_open) return;
    ImDrawList* parent_dl = ImGui::GetWindowDrawList();
    const f32 rnd = S(6.0f);
    parent_dl->AddRectFilled(ImVec2(card.Min.x + S(2.0f), card.Min.y + S(3.0f)),
                             ImVec2(card.Max.x + S(2.0f), card.Max.y + S(4.0f)), col32(g_pal.shadow), rnd);

    ImGui::SetCursorScreenPos(card.Min);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.container_high);
    ImGui::PushStyleColor(ImGuiCol_Border, g_pal.outline_variant);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, rnd);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(8.0f), S(8.0f)));
    const bool open = ImGui::BeginChild("##ed_find_card", card.GetSize(), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);

    if (open) {
        const ImGuiIO& io = ImGui::GetIO();
        const f32 h = ImGui::GetFrameHeight();
        const f32 gap = S(4.0f);
        const f32 avail_w = ImGui::GetContentRegionAvail().x;
        const f32 chev_w = h;
        const f32 btn_case_w = floorf(ImGui::CalcTextSize("Aa").x + S(10.0f));
        const f32 btn_word_w = floorf(ImGui::CalcTextSize("ab").x + S(10.0f));

        char count_str[32];
        bool no_res = false;
        if (!t->find_buf[0]) {
            count_str[0] = 0;
        } else if (t->search.matches.count > 0) {
            snprintf(count_str, sizeof(count_str), "%d of %u", t->search.current >= 0 ? t->search.current + 1 : 0, t->search.matches.count);
        } else {
            str_copy(count_str, sizeof(count_str), "No results");
            no_res = true;
        }
        const f32 count_w = count_str[0] ? floorf(ImGui::CalcTextSize(count_str).x + S(8.0f)) : 0.0f;
        const f32 fixed_right = count_w + btn_case_w + btn_word_w + h * 3.0f + gap * 6.0f;
        f32 input_w = avail_w - chev_w - gap - fixed_right;
        if (input_w < S(60.0f)) input_w = S(60.0f);

        // Row 1: toggle replace, find input, count, Aa, ab, prev, next, close
        if (ui_icon_button("##ed_repl_tog", t->replace_open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, "Toggle Replace (Ctrl+H)", chev_w)) {
            t->replace_open = !t->replace_open;
        }
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(input_w);
        if (t->find_focus) {
            ImGui::SetKeyboardFocusHere();
            t->find_focus = false;
        }
        const bool find_enter = ImGui::InputTextWithHint("##ed_find_in", "Find", t->find_buf, sizeof(t->find_buf), ImGuiInputTextFlags_EnterReturnsTrue);
        const bool find_edited = ImGui::IsItemEdited();
        if (find_edited) {
            text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
            if (t->search.matches.count > 0) {
                text_search_step(&t->search, &t->buf, true);
                t->scroll_to_cursor = true;
            }
        }
        if (find_enter) {
            text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
            if (text_search_step(&t->search, &t->buf, !io.KeyShift)) t->scroll_to_cursor = true;
            ImGui::SetKeyboardFocusHere(-1);
        }

        if (count_str[0]) {
            ImGui::SameLine(0.0f, gap);
            const ImVec2 cp = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(count_w, h));
            ImGui::GetWindowDrawList()->AddText(ImVec2(cp.x + S(2.0f), floorf(cp.y + (h - ImGui::GetFontSize()) * 0.5f)),
                                                col32(no_res ? g_pal.error : g_pal.on_surface_variant), count_str);
        }

        ImGui::SameLine(0.0f, gap);
        if (draw_pill_toggle("##ed_f_case", "Aa", t->find_case, "Match Case")) {
            t->find_case = !t->find_case;
            text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
        }
        ImGui::SameLine(0.0f, gap);
        if (draw_pill_toggle("##ed_f_word", "ab", t->find_word, "Match Whole Word")) {
            t->find_word = !t->find_word;
            text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("##ed_f_prev", ICON_CHEVRON_UP, "Previous Match (Shift+Enter)", h, false, t->search.matches.count > 0)) {
            if (text_search_step(&t->search, &t->buf, false)) t->scroll_to_cursor = true;
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("##ed_f_next", ICON_CHEVRON_DOWN, "Next Match (Enter)", h, false, t->search.matches.count > 0)) {
            if (text_search_step(&t->search, &t->buf, true)) t->scroll_to_cursor = true;
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("##ed_f_close", ICON_CLOSE, "Close (Esc)", h)) {
            t->find_open = false;
            t->focus_editor = true;
        }

        // Row 2: Replace input + Replace + All
        if (t->replace_open) {
            ImGui::Dummy(ImVec2(chev_w, h));
            ImGui::SameLine(0.0f, gap);
            const ImGuiStyle& st = ImGui::GetStyle();
            const f32 w_repl = floorf(ImGui::CalcTextSize("Replace").x + st.FramePadding.x * 2.0f);
            const f32 w_all = floorf(ImGui::CalcTextSize("All").x + st.FramePadding.x * 2.0f);
            f32 repl_w = avail_w - chev_w - gap - w_repl - w_all - gap * 2.0f;
            if (repl_w < S(60.0f)) repl_w = S(60.0f);
            ImGui::SetNextItemWidth(repl_w);
            const bool repl_enter = ImGui::InputTextWithHint("##ed_repl_in", "Replace", t->replace_buf, sizeof(t->replace_buf), ImGuiInputTextFlags_EnterReturnsTrue);
            if (repl_enter) {
                text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
                if (text_search_replace_one(&t->search, &t->buf, t->replace_buf, (u32)strlen(t->replace_buf))) {
                    t->scroll_to_cursor = true;
                }
                ImGui::SetKeyboardFocusHere(-1);
            }
            ImGui::SameLine(0.0f, gap);
            ImGui::BeginDisabled(t->search.matches.count == 0);
            if (ui_button("Replace##ed_repl_one", UI_BTN_TONAL, ImVec2(w_repl, h))) {
                text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
                if (text_search_replace_one(&t->search, &t->buf, t->replace_buf, (u32)strlen(t->replace_buf))) {
                    t->scroll_to_cursor = true;
                }
            }
            ImGui::SameLine(0.0f, gap);
            if (ui_button("All##ed_repl_all", UI_BTN_TONAL, ImVec2(w_all, h))) {
                text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
                const u32 replaced = text_search_replace_all(&t->search, &t->buf, t->replace_buf, (u32)strlen(t->replace_buf));
                if (replaced > 0) {
                    char msg[64];
                    snprintf(msg, sizeof(msg), "Replaced %u %s", replaced, replaced == 1 ? "occurrence" : "occurrences");
                    editor_tab_set_toast(t, msg);
                    t->scroll_to_cursor = true;
                }
            }
            ImGui::EndDisabled();
        }

        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            t->find_open = false;
            t->focus_editor = true;
        }
    }
    ImGui::EndChild();
}

static void draw_goto_overlay(EditorTab* t, ImRect card) {
    if (!t->goto_open) return;
    ImDrawList* parent_dl = ImGui::GetWindowDrawList();
    const f32 rnd = S(6.0f);
    parent_dl->AddRectFilled(ImVec2(card.Min.x + S(2.0f), card.Min.y + S(3.0f)),
                             ImVec2(card.Max.x + S(2.0f), card.Max.y + S(4.0f)), col32(g_pal.shadow), rnd);

    ImGui::SetCursorScreenPos(card.Min);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.container_high);
    ImGui::PushStyleColor(ImGuiCol_Border, g_pal.outline_variant);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, rnd);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(8.0f), S(8.0f)));
    const bool open = ImGui::BeginChild("##ed_goto_card", card.GetSize(), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(2);

    if (open) {
        char hint[48];
        snprintf(hint, sizeof(hint), "Go to line (1-%u)...", text_buf_line_count(&t->buf));
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        const bool just_focused = t->goto_focus;
        if (t->goto_focus) {
            t->goto_buf[0] = 0;
            ImGui::SetKeyboardFocusHere();
            t->goto_focus = false;
        }
        const bool enter = ImGui::InputTextWithHint("##ed_goto_in", hint, t->goto_buf, sizeof(t->goto_buf),
                                                    ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue);
        const bool esc = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        const bool clicked_out = !just_focused && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !card.Contains(ImGui::GetIO().MousePos);
        if (enter) {
            const u32 ln = (u32)strtoul(t->goto_buf, nullptr, 10);
            if (ln > 0) editor_tab_goto_line(t, ln);
            t->goto_open = false;
            t->focus_editor = true;
        } else if (esc || clicked_out) {
            t->goto_open = false;
            if (esc) t->focus_editor = true;
        }
    }
    ImGui::EndChild();
}

// ---- Raw Editor Canvas -------------------------------------------------------------------------------------

static RawLayoutResult draw_raw_editor(EditorTab* t, bool vim_enabled, EditorViewActions* out,
                                       ImVec2 pane_pos, f32 pane_w, f32 pane_h, bool global_consumed) {
    RawLayoutResult res = {};
    if (pane_w <= 2.0f || pane_h <= 2.0f) return res;

    RawMetrics m = {};
    m.font = mono_font();
    m.font_sz = px(ImGui::GetFontSize() * 0.94f);
    m.baked = m.font->GetFontBaked(m.font_sz);
    m.space_w = m.baked->GetCharAdvance((ImWchar)' ');
    if (m.space_w < 1.0f) m.space_w = m.font_sz * 0.6f;
    m.line_h = px(m.font_sz * 1.48f);
    m.tab_w = t->buf.tab_width ? t->buf.tab_width : 4u;

    const u32 init_lc = text_buf_line_count(&t->buf);
    char digits_buf[16];
    snprintf(digits_buf, sizeof(digits_buf), "%u", init_lc);
    u32 digits = (u32)strlen(digits_buf);
    if (digits < 3u) digits = 3u;
    m.gutter_w = px(m.space_w * (f32)(digits + 1) + S(16.0f));
    m.text_pad_l = S(10.0f);
    m.text_pad_r = S(14.0f);
    m.text_pad_t = S(6.0f);
    m.avail_text_w = pane_w - m.gutter_w - m.text_pad_l - m.text_pad_r;
    if (m.avail_text_w < m.space_w * 4.0f) m.avail_text_w = m.space_w * 4.0f;

    // Maintain caches
    ensure_hl_cache(t);
    ensure_wrap_cache(t, m);

    // Maintain search match cache when Find is open
    if (t->find_open) {
        if (t->find_buf[0]) {
            if (t->search.buf_gen != t->buf.edit_gen || strcmp(t->search.query, t->find_buf) != 0 ||
                t->search.case_sensitive != t->find_case || t->search.whole_word != t->find_word) {
                text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
            }
        } else if (t->search.matches.count > 0 || t->search.query[0]) {
            t->search.matches.count = 0;
            t->search.current = -1;
            t->search.query[0] = 0;
        }
    }

    const ImRect find_rect = t->find_open ? compute_find_rect(t, pane_pos, pane_w) : ImRect();
    const ImRect goto_rect = t->goto_open ? compute_goto_rect(pane_pos, pane_w) : ImRect();
    const ImGuiIO& io = ImGui::GetIO();
    const bool mouse_on_overlay = (t->find_open && find_rect.Contains(io.MousePos)) ||
                                  (t->goto_open && goto_rect.Contains(io.MousePos));

    ImGui::SetCursorScreenPos(pane_pos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool visible = ImGui::BeginChild("##ed_canvas", ImVec2(pane_w, pane_h), ImGuiChildFlags_None,
                                           ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNav);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    if (visible) {
        const ImGuiID canvas_id = ImGui::GetID("##ed_canvas_id");
        if (t->focus_editor) {
            ImGui::SetWindowFocus();
            ImGui::ClearActiveID();
            t->focus_editor = false;
            t->blink_t = timer_now();
        }

        const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        const bool win_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_None);
        const ImGuiWindow* nav_win = ImGui::GetCurrentContext()->NavWindow;
        const bool in_other_pane = nav_win &&
            (strstr(nav_win->Name, "##ed_find_card") != nullptr ||
             strstr(nav_win->Name, "##ed_goto_card") != nullptr ||
             strstr(nav_win->Name, "##md_preview") != nullptr);
        const bool canvas_focused = !any_popup && !t->find_focus && !t->goto_focus && !ImGui::IsAnyItemActive() &&
                                    (win_focused || (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootWindow) && !in_other_pane));
        const bool canvas_hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_None) && !mouse_on_overlay && !any_popup;

        // Keyboard editing
        const u64 prev_gen = t->buf.edit_gen;
        const u32 prev_cur = t->buf.cursor;
        if (canvas_focused && !global_consumed) {
            u32 page_lines = (u32)(pane_h / m.line_h);
            if (page_lines < 1u) page_lines = 1u;
            const bool typed = handle_canvas_keyboard(t, vim_enabled, out, canvas_id, page_lines);
            if (typed || t->buf.edit_gen != prev_gen || t->buf.cursor != prev_cur) {
                t->blink_t = timer_now();
                t->scroll_to_cursor = true;
            }
        }

        if (t->buf.edit_gen != prev_gen) {
            res.edited = true;
            ensure_hl_cache(t);
            ensure_wrap_cache(t, m);
        }

        const u32 total_vrows = vrow_count(t);
        const f32 doc_h = m.text_pad_t + (f32)total_vrows * m.line_h;
        const f32 content_h = doc_h + pane_h * 0.30f;
        const f32 max_scroll_y = content_h > pane_h ? (content_h - pane_h) : 0.0f;
        t->scroll_y = ImClamp(t->scroll_y, 0.0f, max_scroll_y);
        t->last_max_scroll_y = max_scroll_y;
        t->last_raw_doc_h = doc_h;
        t->last_raw_total_h = content_h;
        t->last_raw_line_h = m.line_h;
        t->last_raw_pad_t = m.text_pad_t;

        u32 first_vr = (u32)(t->scroll_y > 0.0f ? floorf(t->scroll_y / m.line_h) : 0.0f);
        u32 vis_rows = (u32)ceilf(pane_h / m.line_h) + 2u;
        u32 last_vr = first_vr + vis_rows;
        if (last_vr > total_vrows) last_vr = total_vrows;

        f32 max_scroll_x = 0.0f;
        if (!t->word_wrap) {
            const f32 max_w = estimate_max_line_width(t, m, first_vr, last_vr);
            const f32 total_w = max_w + m.space_w * 4.0f;
            max_scroll_x = total_w > m.avail_text_w ? (total_w - m.avail_text_w) : 0.0f;
            t->scroll_x = ImClamp(t->scroll_x, 0.0f, max_scroll_x);
        } else {
            t->scroll_x = 0.0f;
        }

        // Scroll to cursor when requested
        if (t->scroll_to_cursor) {
            const u32 cur_vr = vrow_of_offset(t, t->buf.cursor);
            u32 cln = 0, crs = 0, cre = 0;
            bool cfirst = false;
            vrow_info(t, cur_vr, &cln, &crs, &cre, &cfirst);
            const u32 clamp_cur = t->buf.cursor < crs ? crs : (t->buf.cursor > cre ? cre : t->buf.cursor);
            const f32 cur_x = measure_row_x(m, text_buf_cstr(&t->buf), crs, clamp_cur);
            const f32 cur_y = (f32)cur_vr * m.line_h;
            f32 margin_y = m.line_h * 2.0f;
            if (margin_y > pane_h * 0.25f) margin_y = pane_h * 0.25f;

            const f32 old_sy = t->scroll_y;
            if (cur_y < t->scroll_y + margin_y) {
                t->scroll_y = cur_y - margin_y;
            } else if (cur_y + m.line_h > t->scroll_y + pane_h - m.text_pad_t - margin_y) {
                t->scroll_y = cur_y + m.line_h - (pane_h - m.text_pad_t - margin_y);
            }
            t->scroll_y = ImClamp(t->scroll_y, 0.0f, max_scroll_y);
            if (fabsf(t->scroll_y - old_sy) > 0.5f) res.scroll_changed = true;

            if (!t->word_wrap) {
                f32 margin_x = m.space_w * 6.0f;
                if (margin_x > m.avail_text_w * 0.25f) margin_x = m.avail_text_w * 0.25f;
                if (cur_x < t->scroll_x + margin_x) t->scroll_x = cur_x - margin_x;
                else if (cur_x + m.space_w > t->scroll_x + m.avail_text_w - margin_x) {
                    t->scroll_x = cur_x + m.space_w - (m.avail_text_w - margin_x);
                }
                t->scroll_x = ImClamp(t->scroll_x, 0.0f, max_scroll_x);
            }
            t->scroll_to_cursor = false;

            // Recompute visible range after scrolling
            first_vr = (u32)(t->scroll_y > 0.0f ? floorf(t->scroll_y / m.line_h) : 0.0f);
            last_vr = first_vr + vis_rows;
            if (last_vr > total_vrows) last_vr = total_vrows;
        }

        // Mouse wheel scrolling
        if (canvas_hovered && !t->dragging_split) {
            if (io.MouseWheel != 0.0f) {
                if (io.KeyShift && !t->word_wrap) {
                    t->scroll_x = ImClamp(t->scroll_x - io.MouseWheel * m.space_w * 6.0f, 0.0f, max_scroll_x);
                } else {
                    const f32 old_sy = t->scroll_y;
                    t->scroll_y = ImClamp(t->scroll_y - io.MouseWheel * m.line_h * 3.0f, 0.0f, max_scroll_y);
                    if (fabsf(t->scroll_y - old_sy) > 0.5f) res.scroll_changed = true;
                }
            }
            if (io.MouseWheelH != 0.0f && !t->word_wrap) {
                t->scroll_x = ImClamp(t->scroll_x - io.MouseWheelH * m.space_w * 6.0f, 0.0f, max_scroll_x);
            }
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImRect pane_rect(pane_pos.x, pane_pos.y, pane_pos.x + pane_w, pane_pos.y + pane_h);
        const ImGuiID vsb_id = ImGui::GetID("##ed_vsb");
        const ImGuiID hsb_id = ImGui::GetID("##ed_hsb");

        // Check if mouse is currently interacting with scrollbars before text selection
        const bool on_vsb_track = (max_scroll_y >= 1.0f) &&
            ImRect(pane_rect.Max.x - S(12.0f), pane_rect.Min.y, pane_rect.Max.x, pane_rect.Max.y).Contains(io.MousePos);
        const bool on_hsb_track = (!t->word_wrap && max_scroll_x >= 1.0f) &&
            ImRect(pane_rect.Min.x + m.gutter_w, pane_rect.Max.y - S(12.0f), pane_rect.Max.x, pane_rect.Max.y).Contains(io.MousePos);
        const bool sb_busy = (s_sb_drag.id == vsb_id || s_sb_drag.id == hsb_id || on_vsb_track || on_hsb_track);

        // Mouse cursor & selection clicks/drags
        if (canvas_hovered && !sb_busy && !t->dragging_split) {
            ImGui::SetMouseCursor(io.MousePos.x >= pane_pos.x + m.gutter_w ? ImGuiMouseCursor_TextInput : ImGuiMouseCursor_Arrow);
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                ImGui::SetWindowFocus();
                t->blink_t = timer_now();
                const u32 off = hit_test_canvas(t, m, pane_pos, io.MousePos);
                if (io.MousePos.x < pane_pos.x + m.gutter_w) {
                    const u32 ln = text_buf_line_of(&t->buf, off);
                    text_buf_select_line(&t->buf, ln);
                    if (vim_enabled && t->vim.mode == VIM_NORMAL) {
                        t->vim.mode = VIM_VISUAL_LINE;
                        t->vim.visual_anchor = text_buf_line_start(&t->buf, ln);
                    }
                } else {
                    const int clicks = io.MouseClickedCount[0];
                    if (clicks >= 3) {
                        const u32 ln = text_buf_line_of(&t->buf, off);
                        text_buf_select_line(&t->buf, ln);
                        if (vim_enabled && t->vim.mode != VIM_INSERT) {
                            t->vim.mode = VIM_VISUAL_LINE;
                            t->vim.visual_anchor = text_buf_line_start(&t->buf, ln);
                        }
                    } else if (clicks == 2) {
                        text_buf_select_word(&t->buf, off);
                        if (vim_enabled && t->vim.mode != VIM_INSERT && t->buf.anchor != t->buf.cursor) {
                            t->vim.mode = VIM_VISUAL;
                            t->vim.visual_anchor = t->buf.anchor;
                        }
                    } else {
                        if (vim_enabled && t->vim.mode != VIM_INSERT && t->vim.mode != VIM_NORMAL && !io.KeyShift) {
                            t->vim.mode = VIM_NORMAL;
                            t->vim.cmd_len = 0;
                            t->vim.cmd_buf[0] = 0;
                        }
                        if (vim_enabled && io.KeyShift && t->vim.mode == VIM_NORMAL) {
                            t->vim.mode = VIM_VISUAL;
                            t->vim.visual_anchor = t->buf.cursor;
                        }
                        text_buf_set_cursor(&t->buf, off, io.KeyShift);
                    }
                }
                t->dragging_sel = true;
            }
        }

        if (t->dragging_sel) {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                // Auto-scroll when dragging above or below viewport
                if (io.MousePos.y < pane_pos.y) {
                    const f32 d = (pane_pos.y - io.MousePos.y) * 0.25f + 2.0f;
                    t->scroll_y = ImClamp(t->scroll_y - d, 0.0f, max_scroll_y);
                    res.scroll_changed = true;
                    app_wake_in(1.0 / 60.0);
                } else if (io.MousePos.y > pane_pos.y + pane_h) {
                    const f32 d = (io.MousePos.y - (pane_pos.y + pane_h)) * 0.25f + 2.0f;
                    t->scroll_y = ImClamp(t->scroll_y + d, 0.0f, max_scroll_y);
                    res.scroll_changed = true;
                    app_wake_in(1.0 / 60.0);
                }
                if (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f || io.MousePos.y < pane_pos.y || io.MousePos.y > pane_pos.y + pane_h) {
                    const u32 off = hit_test_canvas(t, m, pane_pos, io.MousePos);
                    if (off != t->buf.cursor) {
                        if (vim_enabled && t->vim.mode == VIM_NORMAL) {
                            t->vim.mode = VIM_VISUAL;
                            t->vim.visual_anchor = t->buf.anchor;
                        }
                        text_buf_set_cursor(&t->buf, off, true);
                        t->blink_t = timer_now();
                    }
                }
            } else {
                t->dragging_sel = false;
            }
        }

        // Right-click context menu
        if (ImGui::BeginPopupContextWindow("##ed_ctx", ImGuiPopupFlags_MouseButtonRight)) {
            const bool has_any_sel = (t->buf.anchor != t->buf.cursor) ||
                                     (vim_enabled && (t->vim.mode == VIM_VISUAL || t->vim.mode == VIM_VISUAL_LINE));
            if (ImGui::MenuItem("Cut", "Ctrl+X")) { do_cut(t); t->scroll_to_cursor = true; t->focus_editor = true; }
            if (ImGui::MenuItem("Copy", "Ctrl+C", false, has_any_sel || !vim_enabled)) { do_copy(t, vim_enabled); t->focus_editor = true; }
            if (ImGui::MenuItem("Paste", "Ctrl+V")) { do_paste(t); t->scroll_to_cursor = true; t->focus_editor = true; }
            if (ImGui::MenuItem("Select All", "Ctrl+A")) {
                text_buf_select_all(&t->buf);
                if (vim_enabled && t->vim.mode == VIM_NORMAL) {
                    t->vim.mode = VIM_VISUAL;
                    t->vim.visual_anchor = 0;
                }
                t->focus_editor = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Undo", "Ctrl+Z", false, t->buf.undo_pos > 0)) { text_buf_undo(&t->buf); t->scroll_to_cursor = true; t->focus_editor = true; }
            if (ImGui::MenuItem("Redo", "Ctrl+Y", false, t->buf.undo_pos < t->buf.undo.count)) { text_buf_redo(&t->buf); t->scroll_to_cursor = true; t->focus_editor = true; }
            ImGui::Separator();
            if (ImGui::MenuItem("Find", "Ctrl+F")) {
                prefill_find_from_selection(t, vim_enabled);
                t->find_open = true;
                t->find_focus = true;
            }
            if (ImGui::MenuItem("Go to Line...", "Ctrl+G")) {
                t->goto_open = true;
                t->goto_focus = true;
            }
            ImGui::EndPopup();
        }

        // ---- Rendering ----
        const char* text = text_buf_cstr(&t->buf);
        const u32 text_len = t->buf.text.count;
        const u32 cur_line = text_buf_line_of(&t->buf, t->buf.cursor);
        const f32 text_x0 = pane_pos.x + m.gutter_w + m.text_pad_l;
        const f32 text_y_off = px((m.line_h - m.font_sz) * 0.5f);

        // Recompute visible range in case wheel/drag changed scroll_y
        first_vr = (u32)(t->scroll_y > 0.0f ? floorf(t->scroll_y / m.line_h) : 0.0f);
        last_vr = first_vr + vis_rows;
        if (last_vr > total_vrows) last_vr = total_vrows;

        // Gutter background & divider
        const ImVec4 gutter_bg = theme_mix(g_pal.surface, g_pal.page, 0.45f);
        dl->AddRectFilled(pane_pos, ImVec2(pane_pos.x + m.gutter_w, pane_pos.y + pane_h), col32(gutter_bg));
        dl->AddLine(ImVec2(pane_pos.x + m.gutter_w, pane_pos.y), ImVec2(pane_pos.x + m.gutter_w, pane_pos.y + pane_h), col32(g_pal.outline_variant));

        // Precompute selection & bracket matching
        u32 sel_a = 0, sel_b = 0;
        const bool has_sel = compute_sel_range(t, vim_enabled, &sel_a, &sel_b);
        const bool is_vis_line = vim_enabled && t->vim.mode == VIM_VISUAL_LINE;
        u32 vis_la = 0, vis_lb = 0;
        if (is_vis_line) {
            vis_la = text_buf_line_of(&t->buf, t->vim.visual_anchor);
            vis_lb = cur_line;
            if (vis_la > vis_lb) {
                const u32 tmp = vis_la;
                vis_la = vis_lb;
                vis_lb = tmp;
            }
        }

        u32 br_a = 0, br_b = 0;
        bool has_bracket = false;
        if (text_buf_find_matching_bracket(&t->buf, t->buf.cursor, &br_b)) {
            if (t->buf.cursor < text_len && is_bracket_char(text[t->buf.cursor])) {
                br_a = t->buf.cursor;
                has_bracket = true;
            } else if (t->buf.cursor > 0 && is_bracket_char(text[t->buf.cursor - 1])) {
                br_a = t->buf.cursor - 1;
                has_bracket = true;
            }
        }

        // First search match overlapping visible rows
        u32 first_match_idx = 0;
        if (t->find_open && t->search.matches.count > 0 && first_vr < total_vrows) {
            u32 dummy_ln = 0, vis_start_off = 0, dummy_end = 0;
            bool dummy_f = false;
            vrow_info(t, first_vr, &dummy_ln, &vis_start_off, &dummy_end, &dummy_f);
            u32 lo = 0, hi = t->search.matches.count;
            while (lo < hi) {
                const u32 mid = (lo + hi) / 2;
                if (t->search.matches.data[mid].start + t->search.matches.data[mid].len <= vis_start_off) lo = mid + 1;
                else hi = mid;
            }
            first_match_idx = lo;
        }

        const ImU32 active_line_col = col32(g_pal.on_surface, theme_is_dark() ? 0.045f : 0.035f);
        const ImU32 sel_col = ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
        const ImU32 match_bg = col32(g_pal.warn, theme_is_dark() ? 0.20f : 0.18f);
        const ImU32 cur_match_bg = col32(g_pal.warn, theme_is_dark() ? 0.44f : 0.36f);
        const ImU32 cur_match_bd = col32(g_pal.warn, 0.90f);
        const ImU32 br_bg = col32(g_pal.primary, 0.15f);
        const ImU32 br_bd = col32(g_pal.primary, 0.55f);

        const f32 clip_x0 = pane_pos.x + m.gutter_w + 1.0f;
        const f32 clip_x1 = pane_pos.x + pane_w;

        // ---- Draw text area (clipped to text pane) ----
        dl->PushClipRect(ImVec2(clip_x0, pane_pos.y), ImVec2(clip_x1, pane_pos.y + pane_h), true);

        for (u32 vr = first_vr; vr < last_vr; ++vr) {
            u32 ln = 0, r_start = 0, r_end = 0;
            bool is_first = false;
            vrow_info(t, vr, &ln, &r_start, &r_end, &is_first);
            const f32 ry = floorf(pane_pos.y + m.text_pad_t + (f32)vr * m.line_h - t->scroll_y);

            // Active line highlight
            if (ln == cur_line) {
                dl->AddRectFilled(ImVec2(clip_x0, ry), ImVec2(clip_x1, ry + m.line_h), active_line_col);
            }

            // Selection highlight
            if (has_sel) {
                if (is_vis_line) {
                    if (ln >= vis_la && ln <= vis_lb) {
                        dl->AddRectFilled(ImVec2(clip_x0, ry), ImVec2(clip_x1, ry + m.line_h), sel_col);
                    }
                } else if (sel_b > r_start && sel_a <= r_end) {
                    const u32 sa = sel_a > r_start ? sel_a : r_start;
                    const u32 sb = sel_b < r_end ? sel_b : r_end;
                    const f32 xa = text_x0 - t->scroll_x + measure_row_x(m, text, r_start, sa);
                    f32 xb = text_x0 - t->scroll_x + measure_row_x(m, text, r_start, sb);
                    if (sel_b > r_end && r_end == text_buf_line_end(&t->buf, ln)) {
                        xb += m.space_w * 0.65f;
                    }
                    if (xb > xa) {
                        dl->AddRectFilled(ImVec2(xa, ry), ImVec2(xb, ry + m.line_h), sel_col);
                    }
                }
            }

            // Search match highlights
            if (t->find_open && t->search.matches.count > 0) {
                for (u32 mi = first_match_idx; mi < t->search.matches.count; ++mi) {
                    const TextMatch& tm = t->search.matches.data[mi];
                    if (tm.start >= r_end) break;
                    if (tm.start + tm.len <= r_start) {
                        first_match_idx = mi + 1;
                        continue;
                    }
                    const u32 ma = tm.start > r_start ? tm.start : r_start;
                    const u32 mb = (tm.start + tm.len) < r_end ? (tm.start + tm.len) : r_end;
                    const f32 xa = text_x0 - t->scroll_x + measure_row_x(m, text, r_start, ma);
                    const f32 xb = text_x0 - t->scroll_x + measure_row_x(m, text, r_start, mb);
                    const bool is_cur = ((i32)mi == t->search.current);
                    dl->AddRectFilled(ImVec2(xa, ry + 1.0f), ImVec2(xb, ry + m.line_h - 1.0f), is_cur ? cur_match_bg : match_bg, 2.0f);
                    if (is_cur) {
                        dl->AddRect(ImVec2(xa, ry + 1.0f), ImVec2(xb, ry + m.line_h - 1.0f), cur_match_bd, 2.0f);
                    }
                }
            }

            // Matching bracket highlights
            if (has_bracket) {
                const u32 brs[2] = { br_a, br_b };
                for (int bi = 0; bi < 2; ++bi) {
                    const u32 bo = brs[bi];
                    if (bo >= r_start && bo < r_end) {
                        const f32 xa = text_x0 - t->scroll_x + measure_row_x(m, text, r_start, bo);
                        u32 next_bo = bo + 1;
                        const f32 adv = char_advance(m.baked, m.space_w, m.tab_w, text, r_end, bo, xa - (text_x0 - t->scroll_x), &next_bo);
                        dl->AddRectFilled(ImVec2(xa, ry + 1.0f), ImVec2(xa + adv, ry + m.line_h - 1.0f), br_bg, 2.0f);
                        dl->AddRect(ImVec2(xa, ry + 1.0f), ImVec2(xa + adv, ry + m.line_h - 1.0f), br_bd, 2.0f);
                    }
                }
            }

            // Syntax-highlighted text slices
            u32 sp = (ln < t->hl_line_first.count) ? t->hl_line_first.data[ln] : 0;
            while (sp < t->hl_spans.count && t->hl_spans.data[sp].start + t->hl_spans.data[sp].len <= r_start) ++sp;

            f32 rx = 0.0f;
            u32 i = r_start;
            while (i < r_end) {
                if (text_x0 - t->scroll_x + rx > clip_x1) break;
                while (sp < t->hl_spans.count && t->hl_spans.data[sp].start + t->hl_spans.data[sp].len <= i) ++sp;

                u8 cls = HL_TEXT;
                u32 seg_end = r_end;
                if (sp < t->hl_spans.count) {
                    const HlSpan& h = t->hl_spans.data[sp];
                    if (h.start <= i) {
                        cls = h.cls;
                        if (h.start + h.len < seg_end) seg_end = h.start + h.len;
                    } else if (h.start < seg_end) {
                        seg_end = h.start;
                    }
                }

                if (text[i] == '\t') {
                    u32 next_i = i + 1;
                    rx += char_advance(m.baked, m.space_w, m.tab_w, text, r_end, i, rx, &next_i);
                    i = next_i;
                    continue;
                }

                u32 j = i;
                while (j < seg_end && text[j] != '\t') ++j;
                if (j == i) j = i + 1;

                const f32 draw_x = text_x0 - t->scroll_x + rx;
                const f32 seg_w = measure_row_x(m, text, i, j);
                if (draw_x + seg_w >= clip_x0) {
                    const ImU32 col = col32(g_pal.syntax[cls < HL_CLASS_COUNT ? cls : 0]);
                    dl->AddText(m.font, m.font_sz, ImVec2(draw_x, ry + text_y_off), col, text + i, text + j);
                }
                rx += seg_w;
                i = j;
            }
        }

        // Cursor rendering
        {
            const u32 cur_vr = vrow_of_offset(t, t->buf.cursor);
            if (cur_vr >= first_vr && cur_vr < last_vr) {
                u32 cln = 0, crs = 0, cre = 0;
                bool cfirst = false;
                vrow_info(t, cur_vr, &cln, &crs, &cre, &cfirst);
                const u32 clamp_cur = t->buf.cursor < crs ? crs : (t->buf.cursor > cre ? cre : t->buf.cursor);
                const f32 rel_cx = measure_row_x(m, text, crs, clamp_cur);
                const f32 cx = floorf(text_x0 - t->scroll_x + rel_cx);
                const f32 cy = floorf(pane_pos.y + m.text_pad_t + (f32)cur_vr * m.line_h - t->scroll_y);
                const bool block_cursor = vim_enabled && (t->vim.mode == VIM_NORMAL || t->vim.mode == VIM_VISUAL || t->vim.mode == VIM_VISUAL_LINE);

                if (canvas_focused) {
                    const f64 elapsed = timer_now() - t->blink_t;
                    const f64 phase = fmod(elapsed >= 0.0 ? elapsed : 0.0, 1.0);
                    const bool show_cur = phase < 0.58;
                    const f64 next_flip = show_cur ? (0.58 - phase) : (1.0 - phase);
                    app_wake_in(next_flip + 0.01);

                    if (show_cur) {
                        if (block_cursor) {
                            f32 cw = m.space_w;
                            u32 next_ch = clamp_cur;
                            bool has_glyph = false;
                            if (clamp_cur < cre && text[clamp_cur] != '\t') {
                                cw = char_advance(m.baked, m.space_w, m.tab_w, text, cre, clamp_cur, rel_cx, &next_ch);
                                if (cw < m.space_w * 0.5f) cw = m.space_w;
                                has_glyph = (next_ch > clamp_cur);
                            }
                            dl->AddRectFilled(ImVec2(cx, cy + 1.0f), ImVec2(cx + cw, cy + m.line_h - 1.0f), col32(g_pal.primary, 0.72f), 1.0f);
                            if (has_glyph) {
                                dl->AddText(m.font, m.font_sz, ImVec2(cx, cy + text_y_off), col32(g_pal.on_primary), text + clamp_cur, text + next_ch);
                            }
                        } else {
                            dl->AddRectFilled(ImVec2(cx, cy + 1.0f), ImVec2(cx + S(2.0f), cy + m.line_h - 1.0f), col32(g_pal.primary));
                        }
                    }
                } else {
                    // Subtle unfocused cursor indicator
                    if (block_cursor) {
                        dl->AddRect(ImVec2(cx, cy + 1.0f), ImVec2(cx + m.space_w, cy + m.line_h - 1.0f), col32(g_pal.primary, 0.45f), 1.0f);
                    } else {
                        dl->AddRectFilled(ImVec2(cx, cy + 1.0f), ImVec2(cx + S(1.5f), cy + m.line_h - 1.0f), col32(g_pal.primary, 0.35f));
                    }
                }
            }
        }

        dl->PopClipRect();

        // ---- Draw gutter line numbers ----
        dl->PushClipRect(pane_pos, ImVec2(pane_pos.x + m.gutter_w, pane_pos.y + pane_h), true);
        const f32 num_right = pane_pos.x + m.gutter_w - S(10.0f);
        for (u32 vr = first_vr; vr < last_vr; ++vr) {
            u32 ln = 0, r_start = 0, r_end = 0;
            bool is_first = false;
            vrow_info(t, vr, &ln, &r_start, &r_end, &is_first);
            if (!is_first) continue;
            const f32 ry = floorf(pane_pos.y + m.text_pad_t + (f32)vr * m.line_h - t->scroll_y);
            char nbuf[16];
            snprintf(nbuf, sizeof(nbuf), "%u", ln + 1);
            const f32 nw = text_width(m.font, m.font_sz, nbuf, nullptr);
            const ImU32 ncol = (ln == cur_line) ? col32(g_pal.on_surface) : col32(g_pal.on_surface_variant, 0.70f);
            dl->AddText(m.font, m.font_sz, ImVec2(floorf(num_right - nw), ry + text_y_off), ncol, nbuf);
        }
        dl->PopClipRect();

        // ---- Overlay scrollbars ----
        draw_overlay_vscrollbar(dl, vsb_id, pane_rect, &t->scroll_y, max_scroll_y, pane_h, canvas_hovered, &res.scroll_changed);
        if (!t->word_wrap) {
            draw_overlay_hscrollbar(dl, hsb_id, pane_rect, pane_pos.x + m.gutter_w, &t->scroll_x, max_scroll_x, m.avail_text_w, canvas_hovered);
        }
    }
    ImGui::EndChild();

    // Floating overlays drawn as sibling children above the canvas
    if (t->find_open) draw_find_overlay(t, find_rect);
    if (t->goto_open) draw_goto_overlay(t, goto_rect);

    return res;
}

// ---- Read-Only Markdown Preview Pane -----------------------------------------------------------------------

static f32 raw_y_for_line(const EditorTab* t, u32 line, f32 line_h, f32 pad_t) {
    const u32 lc = text_buf_line_count(&t->buf);
    const u32 tv = vrow_count(t);
    if (line >= lc) return pad_t + (f32)tv * line_h;
    if (t->word_wrap && line < t->line_first_vrow.count) return pad_t + (f32)t->line_first_vrow.data[line] * line_h;
    return pad_t + (f32)line * line_h;
}

static void rebuild_sync_points(EditorTab* t, f32 prev_pad_y) {
    md_sync_begin(&t->sync_pts);
    const f32 lh = t->last_raw_line_h > 1.0f ? t->last_raw_line_h : S(20.0f);
    const f32 pt = t->last_raw_pad_t;
    for (u32 i = 0; i < t->md_anchors.count; ++i) {
        const MdSyncAnchor& a = t->md_anchors.data[i];
        const f32 ry0 = raw_y_for_line(t, a.src_line, lh, pt);
        const f32 ry1 = raw_y_for_line(t, a.src_end_line, lh, pt);
        md_sync_add(&t->sync_pts, ry0, prev_pad_y + a.y0);
        md_sync_add(&t->sync_pts, ry1, prev_pad_y + a.y1);
    }
    md_sync_finish(&t->sync_pts, t->last_raw_doc_h, t->last_raw_total_h, t->last_prev_doc_h, t->last_prev_total_h);
}

static void draw_markdown_preview(EditorTab* t, ImVec2 pane_pos, f32 pane_w, f32 pane_h,
                                  bool in_split, bool sync_from_raw) {
    if (pane_w <= 2.0f || pane_h <= 2.0f) return;
    if (!t->md_cache_key) t->md_cache_key = alloc_md_cache_key();

    ImGui::SetCursorScreenPos(pane_pos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool open = ImGui::BeginChild("##md_preview", ImVec2(pane_w, pane_h), ImGuiChildFlags_None, ImGuiWindowFlags_None);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    if (open) {
        const ImGuiID sb_id = ImGui::GetID("##md_preview_vsb");
        const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        const ImGuiIO& io = ImGui::GetIO();
        const bool user_scrolling_prev = (s_sb_drag.id == sb_id) || (hovered && io.MouseWheel != 0.0f);

        // Pre-draw sync from raw -> preview using cached anchor curve (0-frame lag when scrolling raw pane).
        bool applied_raw_sync = false;
        if (in_split && sync_from_raw && !user_scrolling_prev && t->sync_pts.count >= 2 && t->last_preview_max_y > 0.5f) {
            const f32 target = floorf(md_sync_scroll_raw_to_preview(t->sync_pts.data, t->sync_pts.count,
                                                                    t->scroll_y, t->last_max_scroll_y,
                                                                    t->last_preview_max_y, pane_h) + 0.5f);
            ImGui::SetScrollY(target);
            t->preview_scroll_y = target;
            t->prev_scroll_valid = true;
            applied_raw_sync = true;
        }

        const f32 pad_x = S(24.0f);
        const f32 pad_y = S(18.0f);
        const f32 max_read_w = S(860.0f);
        const f32 inner_w = pane_w - pad_x * 2.0f;
        const f32 content_w = inner_w > max_read_w ? max_read_w : (inner_w > S(120.0f) ? inner_w : S(120.0f));
        const f32 left_x = pane_w > content_w + pad_x * 2.0f ? floorf((pane_w - content_w) * 0.5f) : pad_x;

        const u64 cache_key = t->md_cache_key + (t->buf.edit_gen & 0xFFFFFFull);
        const MdCached* cached = md_cache_get(cache_key, text_buf_cstr(&t->buf), t->buf.text.count);

        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 draw_pos(origin.x + left_x, origin.y + pad_y);
        MdDrawOpts opts = {};
        if (in_split) opts.anchors = &t->md_anchors;
        const f32 md_h = cached ? md_draw(cached, draw_pos, content_w, false, &opts) : 0.0f;

        const f32 prev_doc_h = pad_y + md_h;
        const f32 prev_total_h = prev_doc_h + pad_y + (in_split ? pane_h * 0.30f : S(24.0f));
        t->last_prev_doc_h = prev_doc_h;
        t->last_prev_total_h = prev_total_h;

        ImGui::SetCursorScreenPos(origin);
        ImGui::Dummy(ImVec2(pane_w, prev_total_h));

        f32 sy = ImGui::GetScrollY();
        const f32 max_sy = ImGui::GetScrollMaxY();

        // Subtle interactive vertical overlay scrollbar
        bool sb_moved = false;
        const ImRect win_rect(pane_pos.x, pane_pos.y, pane_pos.x + pane_w, pane_pos.y + pane_h);
        draw_overlay_vscrollbar(ImGui::GetWindowDrawList(), sb_id, win_rect, &sy, max_sy, pane_h, hovered, &sb_moved);
        if (sb_moved) {
            ImGui::SetScrollY(sy);
        }

        if (in_split) {
            rebuild_sync_points(t, pad_y);

            const bool prev_scrolled_by_user =
                !applied_raw_sync && !sync_from_raw && t->prev_scroll_valid &&
                (sb_moved || (hovered && fabsf(sy - t->preview_scroll_y) > 0.5f));

            if (sync_from_raw || t->sync_need_init) {
                if (!user_scrolling_prev) {
                    const f32 target = floorf(md_sync_scroll_raw_to_preview(t->sync_pts.data, t->sync_pts.count,
                                                                            t->scroll_y, t->last_max_scroll_y,
                                                                            max_sy, pane_h) + 0.5f);
                    if (fabsf(target - sy) > 1.0f) {
                        ImGui::SetScrollY(target);
                        sy = target;
                        app_wake();
                    }
                }
                t->sync_need_init = false;
            } else if (prev_scrolled_by_user && t->last_max_scroll_y > 0.5f) {
                const f32 target_raw = floorf(md_sync_scroll_preview_to_raw(t->sync_pts.data, t->sync_pts.count,
                                                                            sy, max_sy,
                                                                            t->last_max_scroll_y, pane_h) + 0.5f);
                if (fabsf(target_raw - t->scroll_y) > 0.5f) {
                    t->scroll_y = target_raw;
                    app_wake();
                }
            }
        }

        t->preview_scroll_y = sy;
        t->last_preview_max_y = max_sy;
        t->prev_scroll_valid = true;
    }
    ImGui::EndChild();
}

// ---- Status Bar --------------------------------------------------------------------------------------------

static void draw_status_bar(EditorTab* t, bool vim_enabled, ImVec2 pos, f32 width, f32 height) {
    ImGui::SetCursorScreenPos(pos);
    ImGui::Dummy(ImVec2(width, height));

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), col32(g_pal.page));
    dl->AddLine(pos, ImVec2(pos.x + width, pos.y), col32(g_pal.outline_variant));

    ImFont* ui_font = g_fonts.regular ? g_fonts.regular : ImGui::GetFont();
    ImFont* bold_font = g_fonts.bold ? g_fonts.bold : ui_font;
    ImFont* m_font = mono_font();
    const f32 fs = px(ImGui::GetFontSize() * 0.84f);
    const f32 ty = floorf(pos.y + (height - fs) * 0.5f);

    // ---- Left side: Vim mode / command line + transient toast ----
    f32 lx = pos.x + S(10.0f);
    if (vim_enabled) {
        if (t->vim.mode == VIM_COMMAND || t->vim.mode == VIM_SEARCH) {
            char line[300];
            const char pfx = (t->vim.mode == VIM_COMMAND) ? ':' : (t->vim.search_backward ? '?' : '/');
            snprintf(line, sizeof(line), "%c%s", pfx, t->vim.cmd_buf);
            const f32 lw = text_width(m_font, fs, line, nullptr);
            dl->AddText(m_font, fs, ImVec2(lx, ty), col32(g_pal.on_surface), line);
            const f32 cw = m_font->GetFontBaked(fs)->GetCharAdvance((ImWchar)' ');
            dl->AddRectFilled(ImVec2(lx + lw + 1.0f, pos.y + S(4.0f)), ImVec2(lx + lw + 1.0f + cw, pos.y + height - S(4.0f)), col32(g_pal.primary, 0.85f));
            lx += lw + cw + S(12.0f);
        } else {
            const char* mname = vim_mode_name(t->vim.mode);
            ImVec4 bg = g_pal.primary;
            ImVec4 fg = g_pal.on_primary;
            if (t->vim.mode == VIM_INSERT) {
                bg = g_pal.ok;
                fg = theme_is_dark() ? ImVec4(0.05f, 0.14f, 0.08f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
            } else if (t->vim.mode == VIM_VISUAL || t->vim.mode == VIM_VISUAL_LINE) {
                bg = g_pal.warn;
                fg = theme_is_dark() ? ImVec4(0.14f, 0.10f, 0.02f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
            }
            const f32 bpad_x = S(7.0f);
            const f32 bpad_y = S(3.0f);
            const f32 tw = text_width(bold_font, fs, mname, nullptr);
            const f32 bw = tw + bpad_x * 2.0f;
            dl->AddRectFilled(ImVec2(lx, pos.y + bpad_y), ImVec2(lx + bw, pos.y + height - bpad_y), col32(bg), S(3.0f));
            dl->AddText(bold_font, fs, ImVec2(lx + bpad_x, ty), col32(fg), mname);
            lx += bw + S(8.0f);

            if (t->vim.pending_display[0]) {
                const f32 pw = text_width(m_font, fs, t->vim.pending_display, nullptr);
                dl->AddText(m_font, fs, ImVec2(lx, ty), col32(g_pal.on_surface), t->vim.pending_display);
                lx += pw + S(8.0f);
            }
            if (t->vim.status_msg[0]) {
                const f32 sw = text_width(ui_font, fs, t->vim.status_msg, nullptr);
                dl->AddText(ui_font, fs, ImVec2(lx, ty), col32(g_pal.on_surface_variant), t->vim.status_msg);
                lx += sw + S(10.0f);
            }
        }
    }

    if (t->toast[0] && timer_now() < t->toast_until) {
        dl->AddText(ui_font, fs, ImVec2(lx, ty), col32(g_pal.primary), t->toast);
    }

    // ---- Right side: Ln/Col (+ selected), CRLF/LF, UTF-8, Language ----
    u32 ln = 0, col = 0;
    text_buf_pos_of(&t->buf, t->buf.cursor, &ln, &col);
    u32 sel_a = 0, sel_b = 0;
    const bool has_sel = compute_sel_range(t, vim_enabled, &sel_a, &sel_b);

    char pos_str[64];
    if (has_sel && sel_b > sel_a) {
        snprintf(pos_str, sizeof(pos_str), "Ln %u, Col %u (%u selected)", ln + 1, col + 1, sel_b - sel_a);
    } else {
        snprintf(pos_str, sizeof(pos_str), "Ln %u, Col %u", ln + 1, col + 1);
    }
    const char* eol_str = t->buf.crlf ? "CRLF" : "LF";
    const char* enc_str = t->buf.has_bom ? "UTF-8 BOM" : "UTF-8";
    const char* lang_str = editor_lang_label(t->path, t->hl_lang);

    const f32 gap = S(14.0f);
    f32 rx = pos.x + width - S(10.0f);

    // Language (rightmost)
    const f32 w_lang = text_width(ui_font, fs, lang_str, nullptr);
    rx -= w_lang;
    dl->AddText(ui_font, fs, ImVec2(rx, ty), col32(g_pal.on_surface_variant), lang_str);
    rx -= gap;

    // Encoding
    const f32 w_enc = text_width(ui_font, fs, enc_str, nullptr);
    rx -= w_enc;
    dl->AddText(ui_font, fs, ImVec2(rx, ty), col32(g_pal.on_surface_variant), enc_str);
    rx -= gap;

    // Line endings (clickable toggle)
    const f32 w_eol = text_width(ui_font, fs, eol_str, nullptr);
    rx -= w_eol;
    ImGui::SetCursorScreenPos(ImVec2(rx - S(3.0f), pos.y));
    const bool eol_clicked = ImGui::InvisibleButton("##ed_sb_eol", ImVec2(w_eol + S(6.0f), height));
    const bool eol_hov = ImGui::IsItemHovered();
    theme_help("Click to toggle line endings (CRLF / LF)");
    if (eol_hov) dl->AddRectFilled(ImVec2(rx - S(3.0f), pos.y + 1.0f), ImVec2(rx + w_eol + S(3.0f), pos.y + height), col32(g_pal.on_surface, 0.08f));
    dl->AddText(ui_font, fs, ImVec2(rx, ty), col32(eol_hov ? g_pal.on_surface : g_pal.on_surface_variant), eol_str);
    if (eol_clicked) {
        t->buf.crlf = !t->buf.crlf;
        editor_tab_set_toast(t, t->buf.crlf ? "Line endings: CRLF" : "Line endings: LF", 1.8);
    }
    rx -= gap;

    // Cursor position (clickable -> Go to Line)
    const f32 w_pos = text_width(ui_font, fs, pos_str, nullptr);
    rx -= w_pos;
    if (rx > lx + S(8.0f)) {
        ImGui::SetCursorScreenPos(ImVec2(rx - S(3.0f), pos.y));
        const bool pos_clicked = ImGui::InvisibleButton("##ed_sb_pos", ImVec2(w_pos + S(6.0f), height));
        const bool pos_hov = ImGui::IsItemHovered();
        theme_help("Go to Line (Ctrl+G)");
        if (pos_hov) dl->AddRectFilled(ImVec2(rx - S(3.0f), pos.y + 1.0f), ImVec2(rx + w_pos + S(3.0f), pos.y + height), col32(g_pal.on_surface, 0.08f));
        dl->AddText(ui_font, fs, ImVec2(rx, ty), col32(pos_hov ? g_pal.on_surface : g_pal.on_surface_variant), pos_str);
        if (pos_clicked) {
            if (t->is_markdown && t->md_mode == ED_MD_PREVIEW) t->md_mode = ED_MD_RAW;
            t->goto_open = true;
            t->goto_focus = true;
        }
    }
}

// ---- Main Entry Point --------------------------------------------------------------------------------------

void editor_view_draw(EditorTab* t, bool vim_enabled, EditorViewActions* out) {
    EditorViewActions dummy = {};
    if (!out) out = &dummy;
    else *out = {};
    if (!t) return;

    const ImVec2 start_pos = ImGui::GetCursorScreenPos();
    const ImVec2 total_avail = ImGui::GetContentRegionAvail();
    if (total_avail.x < 16.0f || total_avail.y < 32.0f) return;

    // Global keyboard shortcuts (Ctrl+S, Ctrl+W, Ctrl+F, Ctrl+H, Ctrl+G, Ctrl+Tab, Markdown view toggles)
    const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const bool global_consumed = !any_popup && handle_global_shortcuts(t, vim_enabled, out);

    // 1. Toolbar row
    draw_toolbar(t, vim_enabled, out, total_avail.x);

    // 2. Optional external disk-change conflict banner
    if (t->disk_conflict) {
        draw_conflict_banner(t, out, total_avail.x);
    }

    // 3. Main content area (above status bar)
    const ImVec2 body_pos = ImGui::GetCursorScreenPos();
    const f32 status_h = S(24.0f);
    const f32 used_h = body_pos.y - start_pos.y;
    f32 body_h = total_avail.y - used_h - status_h;
    if (body_h < 1.0f) body_h = 1.0f;
    const f32 body_w = total_avail.x;

    if (t->is_markdown && t->md_mode == ED_MD_PREVIEW) {
        draw_markdown_preview(t, body_pos, body_w, body_h, false, false);
    } else if (t->is_markdown && t->md_mode == ED_MD_SPLIT) {
        if (t->split_ratio < 0.2f || t->split_ratio > 0.8f) t->split_ratio = 0.5f;
        const f32 split_w = S(6.0f);
        const f32 avail_split = body_w > split_w + 4.0f ? (body_w - split_w) : 4.0f;
        const f32 left_w = floorf(avail_split * t->split_ratio);
        const f32 right_w = avail_split - left_w;

        const RawLayoutResult rr = draw_raw_editor(t, vim_enabled, out, body_pos, left_w, body_h, global_consumed);

        // Draggable vertical splitter bar
        const ImVec2 sp_pos(body_pos.x + left_w, body_pos.y);
        ImGui::SetCursorScreenPos(sp_pos);
        ImGui::InvisibleButton("##ed_splitter", ImVec2(split_w, body_h));
        const bool sp_hov = ImGui::IsItemHovered();
        const bool sp_act = ImGui::IsItemActive();
        t->dragging_split = sp_act;
        if (sp_hov || sp_act) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (sp_act && avail_split > 10.0f) {
            const f32 nr = (ImGui::GetIO().MousePos.x - body_pos.x) / avail_split;
            t->split_ratio = ImClamp(nr, 0.2f, 0.8f);
            t->sync_need_init = true;
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const f32 mid_x = floorf(sp_pos.x + split_w * 0.5f);
        dl->AddRectFilled(sp_pos, ImVec2(sp_pos.x + split_w, sp_pos.y + body_h), col32(g_pal.page));
        dl->AddLine(ImVec2(mid_x, sp_pos.y), ImVec2(mid_x, sp_pos.y + body_h),
                    col32((sp_hov || sp_act) ? g_pal.primary : g_pal.outline_variant), (sp_hov || sp_act) ? 2.0f : 1.0f);

        draw_markdown_preview(t, ImVec2(body_pos.x + left_w + split_w, body_pos.y), right_w, body_h,
                              true, rr.scroll_changed || rr.edited);
    } else {
        draw_raw_editor(t, vim_enabled, out, body_pos, body_w, body_h, global_consumed);
    }

    // 4. Status bar
    const ImVec2 sb_pos(start_pos.x, body_pos.y + body_h);
    draw_status_bar(t, vim_enabled, sb_pos, body_w, status_h);
}
