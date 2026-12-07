// Custom VS Code-style ImGui text/markdown editor view (app/editor_view.h).
// Renders toolbar, optional disk-conflict banner, Raw (ce_ui CodeCanvas) / Preview / Split panes,
// Find/Replace & Go-to-Line overlays, and status bar.
#include "app/editor_view.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/md_render.h"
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
struct RawLayoutResult {
    bool scroll_changed;
    bool edited;
};
}  // namespace

static u64 s_next_md_key = 1;
static SbDrag s_prev_sb_drag = {};

static f32 S(f32 v) {
    const f32 sc = ImGui::GetStyle().FontScaleDpi;
    return floorf(v * (sc > 0.0f ? sc : theme_scale()) + 0.5f);
}
static ImFont* mono_font() { return g_fonts.mono ? g_fonts.mono : ImGui::GetFont(); }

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
    code_canvas_init(&t->canvas);
    t->search.current = -1;
    t->split_ratio = 0.5f;
    t->focus_editor = true;
    t->sync_need_init = true;
    t->md_cache_key = alloc_md_cache_key();
}

void editor_tab_free(EditorTab* t) {
    if (!t) return;
    text_buf_free(&t->buf);
    vim_free(&t->vim);
    text_search_free(&t->search);
    code_canvas_free(&t->canvas);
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
    t->canvas.scroll_to_cursor = true;
    t->canvas.blink_t = timer_now();
}

// ---- Markdown Preview Overlay Scrollbar --------------------------------------------------------------------

static bool draw_preview_vscrollbar(ImDrawList* dl, ImGuiID id, ImRect pane, f32* scroll_y, f32 max_scroll_y,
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

    const bool dragging = (s_prev_sb_drag.id == id);
    const bool over_track = track.Contains(io.MousePos) && (pane_hovered || dragging);
    bool consumed = false;

    if (dragging) {
        if (!io.MouseDown[0]) {
            s_prev_sb_drag = {};
        } else {
            const f32 range = track_len - thumb_len;
            const f32 nf = range > 0.0f ? ImSaturate((io.MousePos.y - s_prev_sb_drag.grab - track.Min.y) / range) : 0.0f;
            *scroll_y = floorf(nf * max_scroll_y + 0.5f);
            if (out_scrolled) *out_scrolled = true;
            consumed = true;
        }
    } else if (over_track && io.MouseClicked[0] && s_prev_sb_drag.id == 0) {
        const bool on_thumb = io.MousePos.y >= thumb.Min.y && io.MousePos.y <= thumb.Max.y;
        s_prev_sb_drag = { id, on_thumb ? (io.MousePos.y - thumb.Min.y) : (thumb_len * 0.5f) };
        const f32 range = track_len - thumb_len;
        const f32 nf = range > 0.0f ? ImSaturate((io.MousePos.y - s_prev_sb_drag.grab - track.Min.y) / range) : 0.0f;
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
            dl->AddRectFilled(ImVec2(edge - th, track.Min.y), ImVec2(edge, track.Max.y),
                              ImGui::ColorConvertFloat4ToU32(tc), th * 0.5f);
        }
        ImVec4 c = ImGui::GetStyle().Colors[dragging ? ImGuiCol_ScrollbarGrabActive
                                                     : active_bar ? ImGuiCol_ScrollbarGrabHovered
                                                                  : ImGuiCol_ScrollbarGrab];
        c.w *= alpha;
        dl->AddRectFilled(ImVec2(edge - th, ty), ImVec2(edge, ty + thumb_len),
                          ImGui::ColorConvertFloat4ToU32(c), th * 0.5f);
    }
    return consumed || over_track;
}

// ---- Selection Helper for Find Prefill / Status Bar --------------------------------------------------------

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
        if (la > lb) { const u32 tmp = la; la = lb; lb = tmp; }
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
        dl->AddRectFilled(p, b, col32(held ? theme_pressed(g_pal.primary_container)
                                           : hov ? theme_hover(g_pal.primary_container) : g_pal.primary_container),
                          st.FrameRounding);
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
    dl->AddLine(ImVec2(bar_pos.x, bar_pos.y + bar_h - 1.0f), ImVec2(bar_pos.x + width, bar_pos.y + bar_h - 1.0f),
                col32(g_pal.outline_variant));

    const f32 pad_x = S(8.0f);
    const f32 btn_h = ImGui::GetFrameHeight();
    const f32 y = floorf(bar_pos.y + (bar_h - btn_h) * 0.5f);
    const f32 gap = S(4.0f);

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

    const f32 wrap_w = floorf(ImGui::CalcTextSize("Wrap").x + st.FramePadding.x * 2.0f);
    const f32 vim_w = floorf(ImGui::CalcTextSize("Vim").x + st.FramePadding.x * 2.0f);
    const f32 right_total = wrap_w + gap + vim_w + gap + btn_h + gap + btn_h;
    f32 rx = bar_pos.x + width - pad_x - right_total;
    if (rx < left_end + S(8.0f)) rx = left_end + S(8.0f);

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
                                      col32(g_pal.primary_container),
                                      st.FrameRounding > 1.0f ? st.FrameRounding - 1.0f : 0.0f, rflags);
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

    if (!ctrl && !alt && ImGui::IsKeyPressed(ImGuiKey_F3, true) && t->find_buf[0]) {
        text_search_run(&t->search, &t->buf, t->find_buf, t->find_case, t->find_word);
        if (text_search_step(&t->search, &t->buf, !shift)) t->scroll_to_cursor = true;
        return true;
    }
    if (ctrl && !alt) {
        if (!shift && ImGui::IsKeyPressed(ImGuiKey_S, false)) { out->save = true; return true; }
        if (!shift && ImGui::IsKeyPressed(ImGuiKey_W, false)) { out->close_tab = true; return true; }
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
    const bool open = ImGui::BeginChild("##ed_find_card", card.GetSize(),
                                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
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
            snprintf(count_str, sizeof(count_str), "%d of %u",
                     t->search.current >= 0 ? t->search.current + 1 : 0, t->search.matches.count);
        } else {
            str_copy(count_str, sizeof(count_str), "No results");
            no_res = true;
        }
        const f32 count_w = count_str[0] ? floorf(ImGui::CalcTextSize(count_str).x + S(8.0f)) : 0.0f;
        const f32 fixed_right = count_w + btn_case_w + btn_word_w + h * 3.0f + gap * 6.0f;
        f32 input_w = avail_w - chev_w - gap - fixed_right;
        if (input_w < S(60.0f)) input_w = S(60.0f);

        if (ui_icon_button("##ed_repl_tog", t->replace_open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT,
                           "Toggle Replace (Ctrl+H)", chev_w)) {
            t->replace_open = !t->replace_open;
        }
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(input_w);
        if (t->find_focus) {
            ImGui::SetKeyboardFocusHere();
            t->find_focus = false;
        }
        const bool find_enter = ImGui::InputTextWithHint("##ed_find_in", "Find", t->find_buf, sizeof(t->find_buf),
                                                         ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemEdited()) {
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
        if (ui_icon_button("##ed_f_prev", ICON_CHEVRON_UP, "Previous Match (Shift+Enter)", h, false,
                           t->search.matches.count > 0)) {
            if (text_search_step(&t->search, &t->buf, false)) t->scroll_to_cursor = true;
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("##ed_f_next", ICON_CHEVRON_DOWN, "Next Match (Enter)", h, false,
                           t->search.matches.count > 0)) {
            if (text_search_step(&t->search, &t->buf, true)) t->scroll_to_cursor = true;
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("##ed_f_close", ICON_CLOSE, "Close (Esc)", h)) {
            t->find_open = false;
            t->focus_editor = true;
        }

        if (t->replace_open) {
            ImGui::Dummy(ImVec2(chev_w, h));
            ImGui::SameLine(0.0f, gap);
            const ImGuiStyle& st = ImGui::GetStyle();
            const f32 w_repl = floorf(ImGui::CalcTextSize("Replace").x + st.FramePadding.x * 2.0f);
            const f32 w_all = floorf(ImGui::CalcTextSize("All").x + st.FramePadding.x * 2.0f);
            f32 repl_w = avail_w - chev_w - gap - w_repl - w_all - gap * 2.0f;
            if (repl_w < S(60.0f)) repl_w = S(60.0f);
            ImGui::SetNextItemWidth(repl_w);
            const bool repl_enter = ImGui::InputTextWithHint("##ed_repl_in", "Replace", t->replace_buf,
                                                             sizeof(t->replace_buf), ImGuiInputTextFlags_EnterReturnsTrue);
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
    const bool open = ImGui::BeginChild("##ed_goto_card", card.GetSize(),
                                        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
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

// ---- Raw Editor Canvas via libcodeedit ---------------------------------------------------------------------

static CodeCanvasTheme make_canvas_theme() {
    const ImGuiStyle& st = ImGui::GetStyle();
    const bool dk = theme_is_dark();
    CodeCanvasTheme ct;
    code_canvas_default_theme(&ct, dk);
    ct.mono = mono_font();
    ct.font_size = px(ImGui::GetFontSize() * 0.94f);
    ct.line_height_mult = 1.48f;
    ct.ui_scale = st.FontScaleDpi > 0.0f ? st.FontScaleDpi : theme_scale();
    ct.bg = col32(g_pal.surface);
    ct.gutter_bg = col32(theme_mix(g_pal.surface, g_pal.page, 0.45f));
    ct.gutter_border = col32(g_pal.outline_variant);
    ct.line_num = col32(g_pal.on_surface_variant, 0.70f);
    ct.line_num_cur = col32(g_pal.on_surface);
    ct.active_line_bg = col32(g_pal.on_surface, dk ? 0.045f : 0.035f);
    ct.sel_bg = ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
    ct.cursor = col32(g_pal.primary);
    ct.cursor_text = col32(g_pal.on_primary);
    ct.bracket_bg = col32(g_pal.primary, 0.15f);
    ct.bracket_border = col32(g_pal.primary, 0.55f);
    ct.match_bg = col32(g_pal.warn, dk ? 0.20f : 0.18f);
    ct.cur_match_bg = col32(g_pal.warn, dk ? 0.44f : 0.36f);
    ct.cur_match_border = col32(g_pal.warn, 0.90f);
    ct.mark_error = col32(g_pal.error);
    ct.mark_warn = col32(g_pal.warn);
    ct.popup_bg = col32(g_pal.container_high);
    ct.popup_border = col32(g_pal.outline_variant);
    ct.popup_sel_bg = col32(g_pal.primary_container);
    ct.popup_hl = col32(g_pal.primary);
    ct.popup_text = col32(g_pal.on_surface);
    ct.popup_dim = col32(g_pal.on_surface_variant);
    const ImVec4 sb = st.Colors[ImGuiCol_ScrollbarGrab];
    const ImVec4 sbh = st.Colors[ImGuiCol_ScrollbarGrabHovered];
    const ImVec4 sba = st.Colors[ImGuiCol_ScrollbarGrabActive];
    ct.scrollbar = ImGui::ColorConvertFloat4ToU32(sb);
    ct.scrollbar_hovered = ImGui::ColorConvertFloat4ToU32(sbh);
    ct.scrollbar_active = ImGui::ColorConvertFloat4ToU32(sba);
    ImVec4 sbt = sb;
    sbt.w *= 0.35f;
    ct.scrollbar_track = ImGui::ColorConvertFloat4ToU32(sbt);
    for (u32 i = 0; i < HL_CLASS_COUNT; ++i) ct.syntax[i] = col32(g_pal.syntax[i]);
    return ct;
}

static void canvas_wake_cb(void*, f64 sec) { app_wake_in(sec); }

// In split mode the raw pane has no vertical scrollbar of its own: the preview's (rightmost) bar drives both.
static RawLayoutResult draw_raw_editor(EditorTab* t, bool vim_enabled, EditorViewActions* out,
                                       ImVec2 pane_pos, f32 pane_w, f32 pane_h, bool global_consumed,
                                       bool in_split) {
    RawLayoutResult res = {};
    if (pane_w <= 2.0f || pane_h <= 2.0f) return res;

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

    if (t->focus_editor) {
        t->canvas.focus_request = true;
        t->focus_editor = false;
    }
    if (t->scroll_to_cursor) {
        t->canvas.scroll_to_cursor = true;
        t->scroll_to_cursor = false;
    }

    const CodeCanvasTheme ct = make_canvas_theme();
    CodeCanvasOpts opts = {};
    opts.word_wrap = t->word_wrap;
    opts.show_vscrollbar = !in_split;
    opts.vim_enabled = vim_enabled;
    opts.vim = &t->vim;
    opts.search = &t->search;
    opts.show_search_matches = t->find_open && t->search.matches.count > 0;
    opts.allow_completion = true;
    opts.allow_auto_pairs = true;
    opts.block_input = global_consumed || mouse_on_overlay || t->find_focus || t->goto_focus || t->dragging_split;

    CodeCanvasHooks hooks = {};
    hooks.wake_in = canvas_wake_cb;

    ImGui::SetCursorScreenPos(pane_pos);
    CodeCanvasEvents ev = {};
    code_canvas_draw(&t->canvas, &t->buf, "##ed_canvas", pane_w, pane_h, &ct, &opts, &hooks, &ev);

    res.edited = ev.edited;
    res.scroll_changed = ev.scroll_changed;
    if (ev.context_menu_find) {
        prefill_find_from_selection(t, vim_enabled);
        t->find_open = true;
        t->find_focus = true;
    }
    if (ev.context_menu_goto) {
        t->goto_open = true;
        t->goto_focus = true;
    }
    if (ev.vim_action_fired) {
        if (ev.vim_action.kind == VIM_ACT_SAVE) out->save = true;
        else if (ev.vim_action.kind == VIM_ACT_CLOSE) out->close_tab = true;
        else if (ev.vim_action.kind == VIM_ACT_FORCE_CLOSE) out->force_close_tab = true;
        else if (ev.vim_action.kind == VIM_ACT_SAVE_CLOSE) { out->save = true; out->close_tab = true; }
        else if (ev.vim_action.kind == VIM_ACT_SET_WRAP) {
            t->word_wrap = ev.vim_action.flag;
            out->wrap_toggled = true;
        }
    }
    if (ev.toast[0]) editor_tab_set_toast(t, ev.toast);

    if (t->find_open) draw_find_overlay(t, find_rect);
    if (t->goto_open) draw_goto_overlay(t, goto_rect);

    return res;
}

// ---- Read-Only Markdown Preview Pane -----------------------------------------------------------------------

static void rebuild_sync_points(EditorTab* t, f32 prev_pad_y) {
    md_sync_begin(&t->sync_pts);
    for (u32 i = 0; i < t->md_anchors.count; ++i) {
        const MdSyncAnchor& a = t->md_anchors.data[i];
        const f32 ry0 = code_canvas_y_for_line(&t->canvas, &t->buf, a.src_line);
        const f32 ry1 = code_canvas_y_for_line(&t->canvas, &t->buf, a.src_end_line);
        md_sync_add(&t->sync_pts, ry0, prev_pad_y + a.y0);
        md_sync_add(&t->sync_pts, ry1, prev_pad_y + a.y1);
    }
    md_sync_finish(&t->sync_pts, t->canvas.last_doc_h, t->canvas.last_total_h,
                   t->last_prev_doc_h, t->last_prev_total_h);
}

static void draw_markdown_preview(EditorTab* t, ImVec2 pane_pos, f32 pane_w, f32 pane_h,
                                  bool in_split, bool sync_from_raw) {
    if (pane_w <= 2.0f || pane_h <= 2.0f) return;
    if (!t->md_cache_key) t->md_cache_key = alloc_md_cache_key();

    ImGui::SetCursorScreenPos(pane_pos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.surface);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool open = ImGui::BeginChild("##md_preview", ImVec2(pane_w, pane_h), ImGuiChildFlags_None,
                                        ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    if (open) {
        const ImGuiID sb_id = ImGui::GetID("##md_preview_vsb");
        const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        const ImGuiIO& io = ImGui::GetIO();
        const bool user_scrolling_prev = (s_prev_sb_drag.id == sb_id) || (hovered && io.MouseWheel != 0.0f);

        bool applied_raw_sync = false;
        if (in_split && sync_from_raw && !user_scrolling_prev && t->sync_pts.count >= 2 && t->last_preview_max_y > 0.5f) {
            const f32 target = floorf(md_sync_scroll_raw_to_preview(t->sync_pts.data, t->sync_pts.count,
                                                                    t->canvas.scroll_y, t->canvas.last_max_scroll_y,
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

        bool sb_moved = false;
        const ImRect win_rect(pane_pos.x, pane_pos.y, pane_pos.x + pane_w, pane_pos.y + pane_h);
        // Scrolling the raw pane in split mode wakes the shared bar too.
        const bool show_bar = hovered || (in_split && sync_from_raw);
        draw_preview_vscrollbar(ImGui::GetWindowDrawList(), sb_id, win_rect, &sy, max_sy, pane_h, show_bar, &sb_moved);
        if (sb_moved) ImGui::SetScrollY(sy);

        if (in_split) {
            rebuild_sync_points(t, pad_y);

            const bool prev_scrolled_by_user =
                !applied_raw_sync && !sync_from_raw && t->prev_scroll_valid &&
                (sb_moved || (hovered && fabsf(sy - t->preview_scroll_y) > 0.5f));

            if (sync_from_raw || t->sync_need_init) {
                if (!user_scrolling_prev) {
                    const f32 target = floorf(md_sync_scroll_raw_to_preview(t->sync_pts.data, t->sync_pts.count,
                                                                            t->canvas.scroll_y, t->canvas.last_max_scroll_y,
                                                                            max_sy, pane_h) + 0.5f);
                    if (fabsf(target - sy) > 1.0f) {
                        ImGui::SetScrollY(target);
                        sy = target;
                        app_wake();
                    }
                }
                t->sync_need_init = false;
            } else if (prev_scrolled_by_user && t->canvas.last_max_scroll_y > 0.5f) {
                const f32 target_raw = floorf(md_sync_scroll_preview_to_raw(t->sync_pts.data, t->sync_pts.count,
                                                                            sy, max_sy,
                                                                            t->canvas.last_max_scroll_y, pane_h) + 0.5f);
                if (fabsf(target_raw - t->canvas.scroll_y) > 0.5f) {
                    t->canvas.scroll_y = target_raw;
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

    f32 lx = pos.x + S(10.0f);
    if (vim_enabled) {
        if (t->vim.mode == VIM_COMMAND || t->vim.mode == VIM_SEARCH) {
            char line[300];
            const char pfx = (t->vim.mode == VIM_COMMAND) ? ':' : (t->vim.search_backward ? '?' : '/');
            snprintf(line, sizeof(line), "%c%s", pfx, t->vim.cmd_buf);
            const f32 lw = text_width(m_font, fs, line, nullptr);
            dl->AddText(m_font, fs, ImVec2(lx, ty), col32(g_pal.on_surface), line);
            const f32 cw = m_font->GetFontBaked(fs)->GetCharAdvance((ImWchar)' ');
            dl->AddRectFilled(ImVec2(lx + lw + 1.0f, pos.y + S(4.0f)),
                              ImVec2(lx + lw + 1.0f + cw, pos.y + height - S(4.0f)), col32(g_pal.primary, 0.85f));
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

    const f32 w_lang = text_width(ui_font, fs, lang_str, nullptr);
    rx -= w_lang;
    dl->AddText(ui_font, fs, ImVec2(rx, ty), col32(g_pal.on_surface_variant), lang_str);
    rx -= gap;

    const f32 w_enc = text_width(ui_font, fs, enc_str, nullptr);
    rx -= w_enc;
    dl->AddText(ui_font, fs, ImVec2(rx, ty), col32(g_pal.on_surface_variant), enc_str);
    rx -= gap;

    const f32 w_eol = text_width(ui_font, fs, eol_str, nullptr);
    rx -= w_eol;
    ImGui::SetCursorScreenPos(ImVec2(rx - S(3.0f), pos.y));
    const bool eol_clicked = ImGui::InvisibleButton("##ed_sb_eol", ImVec2(w_eol + S(6.0f), height));
    const bool eol_hov = ImGui::IsItemHovered();
    theme_help("Click to toggle line endings (CRLF / LF)");
    if (eol_hov) {
        dl->AddRectFilled(ImVec2(rx - S(3.0f), pos.y + 1.0f), ImVec2(rx + w_eol + S(3.0f), pos.y + height),
                          col32(g_pal.on_surface, 0.08f));
    }
    dl->AddText(ui_font, fs, ImVec2(rx, ty), col32(eol_hov ? g_pal.on_surface : g_pal.on_surface_variant), eol_str);
    if (eol_clicked) {
        t->buf.crlf = !t->buf.crlf;
        editor_tab_set_toast(t, t->buf.crlf ? "Line endings: CRLF" : "Line endings: LF", 1.8);
    }
    rx -= gap;

    const f32 w_pos = text_width(ui_font, fs, pos_str, nullptr);
    rx -= w_pos;
    if (rx > lx + S(8.0f)) {
        ImGui::SetCursorScreenPos(ImVec2(rx - S(3.0f), pos.y));
        const bool pos_clicked = ImGui::InvisibleButton("##ed_sb_pos", ImVec2(w_pos + S(6.0f), height));
        const bool pos_hov = ImGui::IsItemHovered();
        theme_help("Go to Line (Ctrl+G)");
        if (pos_hov) {
            dl->AddRectFilled(ImVec2(rx - S(3.0f), pos.y + 1.0f), ImVec2(rx + w_pos + S(3.0f), pos.y + height),
                              col32(g_pal.on_surface, 0.08f));
        }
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

    const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    const bool global_consumed = !any_popup && handle_global_shortcuts(t, vim_enabled, out);

    draw_toolbar(t, vim_enabled, out, total_avail.x);

    if (t->disk_conflict) {
        draw_conflict_banner(t, out, total_avail.x);
    }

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

        const RawLayoutResult rr = draw_raw_editor(t, vim_enabled, out, body_pos, left_w, body_h, global_consumed, true);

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
        draw_raw_editor(t, vim_enabled, out, body_pos, body_w, body_h, global_consumed, false);
    }

    const ImVec2 sb_pos(start_pos.x, body_pos.y + body_h);
    draw_status_bar(t, vim_enabled, sb_pos, body_w, status_h);
}
