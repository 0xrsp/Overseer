// One chat message (app/chat_internal.h): user bubble, assistant parts (markdown, thinking, tool rows, notices,
// attachments), live indicator and footer. Measure and draw share the code: measure == true draws nothing.
#include "agent/cost.h"
#include "app/app.h"
#include "app/chat_find.h"
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/image_preview.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "llm/tool_pair.h"
#include "project/prompt.h"
#include "text/suggest.h"
#include "text/usage_fmt.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

ChatMetrics chat_metrics() {
    ChatMetrics m;
    m.size = md_body_size();
    m.small = px(m.size * 0.86f);
    m.line_h = px(m.size * 1.45f);
    m.small_h = px(m.small * 1.45f);
    m.pad = px(m.size * 0.7f);
    m.gap = px(m.size * 0.6f);
    return m;
}

void chat_fmt_tokens(char* out, u32 cap, u64 n) {
    if (n < 1000) snprintf(out, cap, "%llu", (unsigned long long)n);
    else if (n < 100000) snprintf(out, cap, "%.1fk", n / 1000.0);
    else if (n < 1000000) snprintf(out, cap, "%lluk", (unsigned long long)(n / 1000));
    else snprintf(out, cap, "%.1fM", n / 1000000.0);
}

static f32 text_part(const ChatPart* p, ImVec2 pos, f32 w, bool measure, const MdDrawOpts* opts = nullptr, f32* max_w = nullptr) {
    const MdCached* c = md_cache_get(p->key, p->text, p->text_len);
    return md_draw(c, pos, w, measure, opts, max_w);
}

// Clickable header row (chevron + label) for collapsible parts. Returns true when clicked.
static bool fold_header(u64 key, const char* label, bool open, ImVec2 pos, f32 h, ImU32 color, bool measure) {
    if (measure) {
        chat_find_measure_scope(pos.y, pos.y + h);
        return false;
    }
    const ChatMetrics cm = chat_metrics();
    const f32 tw = text_width(g_fonts.regular, cm.small, label, label + strlen(label));
    const f32 aw = px(cm.small * 1.1f);
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID((void*)(uintptr_t)key);
    const bool clicked = ImGui::InvisibleButton("##fold", ImVec2(aw + tw + 4, h));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 col = hovered ? col32(g_pal.on_surface) : color;
    ui_icon(dl, ImVec2(pos.x + aw * 0.4f, pos.y + h * 0.5f), open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT, px(cm.small * 0.7f), col);
    const ImVec2 tp(pos.x + aw, pos.y + px((h - cm.small) * 0.5f) - 1);
    chat_find_line(dl, g_fonts.regular, cm.small, tp, pos.x + aw + tw + 4, pos.y, h, label, (u32)strlen(label));
    dl->AddText(g_fonts.regular, cm.small, tp, col, label);
    return clicked;
}

static f32 thinking(const ChatPart* p, bool live, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const bool open = chat_part_open(p->key);
    const bool streaming = live && p->open;
    const bool redacted = p->flags & PF_REDACTED;
    char label[64];
    if (redacted) snprintf(label, sizeof(label), "Thinking (redacted)");
    else if (streaming) snprintf(label, sizeof(label), "Thinking%s", &"..."[2 - ((u32)(ImGui::GetTime() * 3.0) % 3)]);
    else snprintf(label, sizeof(label), "Thinking");
    if (streaming && !measure) app_wake_in(0.3);
    chat_find_set_sub(CHAT_SUB_HEAD, 0);
    if (fold_header(p->key, label, open, pos, cm.small_h, col32(g_pal.on_surface_variant), measure)) chat_part_toggle(p->key);
    f32 y = pos.y + cm.small_h;
    if (open && p->text_len && !redacted) {
        y += px(cm.gap * 0.5f);
        const f32 indent = px(cm.size * 0.9f);
        MdDrawOpts o = {};
        o.color = theme_mix(g_pal.on_surface, g_pal.on_surface_variant, 0.75f);
        o.scale = 0.93f;
        chat_find_set_sub(CHAT_SUB_MAIN, 0);
        const f32 h = text_part(p, ImVec2(pos.x + indent, y), w - indent, measure, &o);
        if (!measure)
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(pos.x + px(cm.size * 0.25f), y), ImVec2(pos.x + px(cm.size * 0.25f) + 2, y + h),
                                                      col32(g_pal.outline_variant), 1.0f);
        y += h;
    }
    return y - pos.y;
}

static f32 notice(const ChatPart* p, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const bool error = p->flags & PF_ERROR;
    const ImU32 col = error ? col32(g_pal.error) : col32(g_pal.on_surface_variant);
    f32 max_w = 0.0f;
    const f32 inner = w * 0.8f;
    const f32 h = md_draw_plain(p->text, p->text_len, g_fonts.regular, cm.small, col, pos, inner, true, &max_w);
    if (!measure) {
        const f32 x = pos.x + px((w - max_w) * 0.5f);
        md_draw_plain(p->text, p->text_len, g_fonts.regular, cm.small, col, ImVec2(x, pos.y), max_w + 1, false);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const f32 ly = pos.y + px(cm.small_h * 0.5f);
        const ImU32 line = col32(g_pal.outline_variant);
        if (x - pos.x > cm.size * 2) {
            dl->AddRectFilled(ImVec2(pos.x, ly), ImVec2(x - cm.size * 0.6f, ly + 1), line);
            dl->AddRectFilled(ImVec2(x + max_w + cm.size * 0.6f, ly), ImVec2(pos.x + w, ly + 1), line);
        }
    }
    return h;
}

static bool attached_text(const ChatPart* p) { return p->kind == PART_TEXT && p->name && p->name[0]; }
static bool app_note(const ChatPart* p) { return p->kind == PART_TEXT && (p->flags & PF_APP_NOTE); }

// A note the app wrote for the model: one foldable row, the whole report when open. Background task updates:
// "Background shell 2 exited with code 0 after 3 s" (the command cut off) or "3 background tasks ended"; CI updates
// (agent/prwatch.h): "Pull request #12 (owner/repo): all 5 checks passed", or "2 pull requests: CI finished";
// changed instructions (project/prompt.h): the new text when open.
void chat_app_note_texts(const ChatPart* p, char* label, u32 label_cap, const char** out_body, u32* out_body_len,
                         bool* out_instr, bool* out_ci) {
    const char* body = p->text;
    const char* end = p->text + p->text_len;
    const char* instr = p->open ? nullptr : prompt_note_rest(p->text);
    const bool ci = p->text_len > 11 && !memcmp(p->text, "[CI update ", 11);
    if (instr) body = instr;
    else if (const char* nl = (const char*)memchr(body, '\n', p->text_len)) body = nl + 1;      // after the "[...]" header line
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
            // "Background shell 2 exited with code 0 after 3 s: <command>": the row stops before the command.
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
    if (instr) snprintf(label, label_cap, ICON_DOCUMENT "  Instructions changed: the agent got the new version");
    else snprintf(label, label_cap, "%s  %s", !ci ? ICON_TERMINAL : failed ? ICON_WARNING : ICON_CHECK, summary);
    if (out_body) *out_body = body;
    if (out_body_len) *out_body_len = body < end ? (u32)(end - body) : 0;
    if (out_instr) *out_instr = instr != nullptr;
    if (out_ci) *out_ci = ci;
}

static f32 app_note_row(const ChatPart* p, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    char label[340];
    const char* body = nullptr;
    u32 body_len = 0;
    bool instr = false, ci = false;
    chat_app_note_texts(p, label, sizeof(label), &body, &body_len, &instr, &ci);
    const bool open = chat_part_open(p->key);
    chat_find_set_sub(CHAT_SUB_HEAD, 0);
    if (fold_header(p->key, label, open, pos, cm.small_h, col32(g_pal.on_surface_variant), measure)) chat_part_toggle(p->key);
    if (!measure && ImGui::IsItemHovered())
        ui_tooltip(instr ? "Your or the project's instructions (saved instructions, AGENTS.md / CLAUDE.md / GEMINI.md) "
                           "changed since the agent last got them: the app sent the current text with this message"
                   : ci  ? "The app told the agent that a pull request's CI finished"
                         : "The app told the agent that background tasks ended");
    f32 y = pos.y + cm.small_h;
    if (open && body_len) {
        y += px(cm.gap * 0.5f);
        const f32 indent = px(cm.size * 0.9f);
        MdDrawOpts o = {};
        o.color = theme_mix(g_pal.on_surface, g_pal.on_surface_variant, 0.75f);
        o.scale = 0.93f;
        chat_find_set_sub(CHAT_SUB_MAIN, 0);
        const MdCached* c = md_cache_get(p->key ^ 0x5bd1e995ull, body, body_len);
        y += md_draw(c, ImVec2(pos.x + indent, y), w - indent, measure, &o);
    }
    return y - pos.y;
}

void chat_attachment_label(const ChatPart* p, char* out, u32 cap) {
    const char* icon = p->kind == PART_IMAGE ? ICON_IMAGE : p->kind == PART_DOCUMENT ? ICON_DOCUMENT : ICON_ATTACH;
    snprintf(out, cap, "%s  %s", icon, p->name && p->name[0] ? p->name : p->text);
}

static f32 attachment(const ChatPart* p, ImVec2 pos, f32 w, bool measure, bool right) {
    const ChatMetrics cm = chat_metrics();
    char label[200];
    chat_attachment_label(p, label, sizeof(label));
    const f32 tw = text_width(g_fonts.regular, cm.small, label, label + strlen(label));
    const f32 cw = tw + 2 * cm.pad < w ? tw + 2 * cm.pad : w, h = cm.small_h + px(cm.pad * 0.5f);
    if (measure) {
        chat_find_measure_scope(pos.y, pos.y + h);
        return h;
    }
    const f32 x = right ? pos.x + w - cw : pos.x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(x, pos.y), ImVec2(x + cw, pos.y + h), col32(g_pal.container), px(cm.size * 0.25f));
    dl->PushClipRect(ImVec2(x, pos.y), ImVec2(x + cw - cm.pad * 0.5f, pos.y + h), true);
    const ImVec2 tp(x + cm.pad, pos.y + px((h - cm.small) * 0.5f));
    chat_find_line(dl, g_fonts.regular, cm.small, tp, x + cw - cm.pad * 0.5f, pos.y, h, label, (u32)strlen(label));
    dl->AddText(g_fonts.regular, cm.small, tp, col32(g_pal.on_surface_variant), label);
    dl->PopClipRect();
    if (attached_text(p) && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(x, pos.y), ImVec2(x + cw, pos.y + h))) {
        const char* body = strstr(p->text, "\n\n");     // after the "Attached file: <name>" line
        chat_text_preview_tooltip(body ? body + 2 : p->text);
    }
    return h;
}

// ---- image thumbnails -----------------------------------------------------------------------------------

// The box a thumbnail fits in (a message `w` wide).
static ImVec2 thumb_box(f32 w) {
    const f32 fs = chat_metrics().size;
    return ImVec2(px(w * 0.75f < fs * 24.0f ? w * 0.75f : fs * 24.0f), px(fs * 12.0f));
}

// measure: only looks (messages are measured off screen too; their images decode once drawn).
static ImageTex thumb_tex(const ChatPart* p, f32 w, bool measure) {
    const ImVec2 box = thumb_box(w);
    return image_tex(p->data, box.x > box.y ? box.x : box.y, !measure);
}

// Images with data are thumbnails; documents, images without data and ones that don't decode stay chips.
static bool is_thumb(const ChatPart* p, f32 w, bool measure) {
    return p->kind == PART_IMAGE && p->data && p->data[0] && !thumb_tex(p, w, measure).failed;
}

bool chat_part_is_thumb(const ChatPart* p, f32 width) { return is_thumb(p, width, true); }

static ImVec2 thumb_size(const ChatPart* p, f32 w, bool measure) {
    const ImVec2 box = thumb_box(w);
    const ImageTex t = thumb_tex(p, w, measure);
    if (t.w) return image_fit(t.w, t.h, box.x, box.y);
    return ImVec2(box.x < box.y ? box.x : box.y, box.y);       // placeholder until decoded
}

static void thumb_draw(const ChatPart* p, ImVec2 a, ImVec2 sz, f32 w) {
    const ChatMetrics cm = chat_metrics();
    const ImVec2 b(a.x + sz.x, a.y + sz.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 r = px(cm.size * 0.25f);
    image_draw(dl, thumb_tex(p, w, false), a, b, r);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID((void*)(uintptr_t)p->key);
    if (ImGui::InvisibleButton("##thumb", sz)) image_viewer_open(p->data, p->name);
    const bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    dl->AddRect(a, b, col32(hov ? g_pal.outline : g_pal.outline_variant), r);
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (p->name && p->name[0] && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) ui_tooltip("%s", p->name);
    }
}

// Thumbnails of parts[0..n) (all is_thumb) in rows, wrapping at w; right-aligned for the user's messages.
static f32 thumb_rows(const ChatPart* parts, u32 n, ImVec2 pos, f32 w, bool measure, bool right) {
    const f32 gap = px(chat_metrics().gap * 0.8f);
    f32 y = 0.0f;
    for (u32 i = 0; i < n;) {
        u32 e = i;
        f32 row_w = 0.0f, row_h = 0.0f;
        for (; e < n; ++e) {
            const ImVec2 s = thumb_size(&parts[e], w, measure);
            if (e > i && row_w + gap + s.x > w) break;
            row_w += (e > i ? gap : 0.0f) + s.x;
            if (s.y > row_h) row_h = s.y;
        }
        if (!measure) {
            f32 x = right ? pos.x + w - row_w : pos.x;
            for (u32 k = i; k < e; ++k) {
                const ImVec2 s = thumb_size(&parts[k], w, false);
                thumb_draw(&parts[k], ImVec2(x, pos.y + y + (right ? row_h - s.y : 0.0f)), s, w);
                x += s.x + gap;
            }
        }
        y += row_h + (e < n ? gap : 0.0f);
        i = e;
    }
    return y;
}

// The run of thumbnails starting at part i: its end (exclusive).
static u32 thumb_run_end(const ChatMsg* m, u32 i, f32 w, bool measure) {
    u32 e = i;
    while (e < m->part_count && is_thumb(&m->parts[e], w, measure)) ++e;
    return e;
}

// ---- user ----------------------------------------------------------------------------------------------

static void copy_user_text(const ChatMsg* m) {
    Vec<char> out = {};
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        if (p->kind != PART_TEXT || attached_text(p) || app_note(p) || !p->text_len) continue;
        if (out.count) vec_append(&out, "\n\n", 2);
        vec_append(&out, p->text, p->text_len);
    }
    vec_push(&out, '\0');
    if (out.data) ImGui::SetClipboardText(out.data);
    vec_free(&out);
}

// Sent time, Copy icon button, and (for the latest prompt message) Unsend icon button.
static f32 user_controls(const ChatMsg* m, bool has_text, bool show_unsend, ImVec2 pos, f32 right_x, bool measure, f32* out_w) {
    const ChatMetrics cm = chat_metrics();
    char time_str[16] = "";
    ufmt_time(m->time_ms, time_str, sizeof(time_str));
    const bool has_time = time_str[0] != 0;
    if (!has_time && !has_text && !show_unsend) {
        if (out_w) *out_w = 0.0f;
        return 0.0f;
    }
    const f32 fs = px(cm.size * 0.73f);
    const f32 row_h = px(fs * 1.2f);
    const f32 bw = row_h;
    const f32 tw = has_time ? text_width(g_fonts.regular, fs, time_str, nullptr) : 0.0f;
    const f32 cw = has_text ? bw : 0.0f;
    const f32 uw = show_unsend ? bw : 0.0f;
    const f32 time_gap = has_time && (has_text || show_unsend) ? px(fs * 0.5f) : 0.0f;
    const f32 btn_gap = has_text && show_unsend ? px(fs * 0.25f) : 0.0f;
    const f32 total_w = tw + time_gap + cw + btn_gap + uw;
    if (out_w) *out_w = total_w;
    if (measure) return row_h;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 dim = col32(g_pal.on_surface_variant, 0.85f);
    const f32 ty = pos.y + px((row_h - fs) * 0.5f);
    f32 x = right_x - total_w;
    if (x < pos.x) x = pos.x;
    if (has_time) {
        dl->AddText(g_fonts.regular, fs, ImVec2(x, ty), dim, time_str);
        x += tw + time_gap;
    }
    const u64 uid = m->part_count ? m->parts[0].key : (u64)m->index + 1;
    if (has_text) {
        ImGui::SetCursorScreenPos(ImVec2(x, pos.y));
        ImGui::PushID((void*)(uintptr_t)uid);
        if (ImGui::InvisibleButton("##ucopy", ImVec2(cw, row_h))) copy_user_text(m);
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_icon(dl, ImVec2(x + cw * 0.5f, pos.y + row_h * 0.5f), ICON_COPY, fs, hov ? col32(g_pal.on_surface) : dim);
        if (hov) ui_tooltip("Copy");
        x += cw + btn_gap;
    }
    if (show_unsend) {
        ImGui::SetCursorScreenPos(ImVec2(x, pos.y));
        ImGui::PushID((void*)(uintptr_t)uid);
        const bool clicked = ImGui::InvisibleButton("##unsend", ImVec2(uw, row_h));
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_icon(dl, ImVec2(x + uw * 0.5f, pos.y + row_h * 0.5f), ICON_UNDO, fs, hov ? col32(g_pal.on_surface) : dim);
        if (hov) ui_tooltip("Unsend (remove from chat and move back to input box)");
        if (clicked)
            if (AgentSession* s = chat_session_current()) sessui_queue_unsend(s, m->index);
    }
    return row_h;
}

static f32 user_msg(const ChatMsg* m, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const f32 pad_x = cm.pad, pad_y = px(cm.pad * 0.7f);
    const f32 max_inner = px(w * 0.8f) - 2 * pad_x;
    f32 text_h = 0.0f, inner = 0.0f;
    f32 tail_w = -1.0f, tail_h = 0.0f;
    u32 texts = 0;
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        if (p->kind != PART_TEXT || attached_text(p) || app_note(p)) continue;
        f32 mw = 0.0f;
        MdDrawOpts opts = {};
        opts.tail_w = &tail_w;
        opts.tail_h = &tail_h;
        if (measure) chat_find_scope(i, CHAT_SUB_MAIN, 0);
        const f32 my = pos.y + pad_y + text_h + (texts ? cm.gap : 0.0f);
        text_h += text_part(p, ImVec2(pos.x, my), max_inner, true, &opts, &mw) + (texts ? cm.gap : 0.0f);
        if (mw > inner) inner = mw;
        ++texts;
    }
    const Transcript* tr = chat_transcript();
    const bool is_prompt = m->index != ~0u && sui_is_prompt_msg(tr, m->index);
    const bool show_unsend = is_prompt && !chat_subview() && m->index == sui_last_prompt(tr);
    f32 y = pos.y;
    if (texts) {
        f32 ctrl_w = 0.0f;
        const f32 ctrl_h = user_controls(m, true, show_unsend, ImVec2(0, 0), 0.0f, true, &ctrl_w);
        const f32 inline_gap = px(cm.size * 0.7f);
        const bool inline_ctrl = ctrl_h > 0.0f && tail_w >= 0.0f && tail_h >= ctrl_h &&
                                 tail_w + inline_gap + ctrl_w <= max_inner;
        if (inline_ctrl && tail_w + inline_gap + ctrl_w > inner) inner = tail_w + inline_gap + ctrl_w;
        else if (!inline_ctrl && ctrl_w > inner) inner = ctrl_w;
        inner = px(inner + 2.0f) < max_inner ? px(inner + 2.0f) : max_inner;
        const f32 ctrl_gap = !inline_ctrl && ctrl_h > 0.0f ? px(cm.gap * 0.15f) : 0.0f;
        const f32 extra_h = !inline_ctrl ? ctrl_gap + ctrl_h : 0.0f;
        const f32 pad_bot = !inline_ctrl && ctrl_h > 0.0f ? px(pad_y * 0.65f) : pad_y;
        const f32 bw = inner + 2 * pad_x, bh = text_h + extra_h + pad_y + pad_bot, bx = pos.x + w - bw;
        if (!measure) {
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(bx, y), ImVec2(bx + bw, y + bh), col32(g_pal.bubble), px(cm.size * 0.5f));
            f32 ty = y + pad_y;
            u32 k = 0;
            for (u32 i = 0; i < m->part_count; ++i) {
                const ChatPart* p = &m->parts[i];
                if (p->kind != PART_TEXT || attached_text(p) || app_note(p)) continue;
                if (k++) ty += cm.gap;
                chat_find_scope(i, CHAT_SUB_MAIN, 0);
                ty += text_part(p, ImVec2(bx + pad_x, ty), inner, false);
            }
            if (ctrl_h > 0.0f) {
                const f32 cy = inline_ctrl ? (ty - tail_h + px((tail_h - ctrl_h) * 0.65f)) : (ty + ctrl_gap);
                user_controls(m, true, show_unsend, ImVec2(bx + pad_x, cy), bx + bw - pad_x, false, nullptr);
            }
            if (m->index != ~0u && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(bx, y), ImVec2(bx + bw, y + bh)) &&
                ImGui::IsMouseReleased(ImGuiMouseButton_Right))
                chat_msg_menu_request(m->index);
        }
        y += bh;
    }
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        const u32 slot = m->part_count + i;
        f32 h = 0.0f;
        const f32 at = y + (y > pos.y ? px(cm.gap * 0.6f) : 0.0f);
        if (is_thumb(p, w, measure)) {
            const u32 e = thumb_run_end(m, i, w, measure);
            h = thumb_rows(p, e - i, ImVec2(pos.x, at), w, measure, true);
            i = e - 1;
        } else if (p->kind == PART_IMAGE || p->kind == PART_DOCUMENT || attached_text(p)) {
            chat_find_scope(slot, CHAT_SUB_ATTACHMENT, 0);
            h = attachment(p, ImVec2(pos.x, at), w, measure, true);
        } else if (p->kind == PART_NOTICE) {
            chat_find_scope(slot, CHAT_SUB_MAIN, 0);
            h = notice(p, ImVec2(pos.x, at), w, measure);
        } else if (app_note(p)) {
            chat_find_scope(slot, CHAT_SUB_HEAD, 0);
            h = app_note_row(p, ImVec2(pos.x, at), w, measure);
        } else if (p->kind == PART_TOOL_RESULT && !chat_result_has_call(p->id)) {
            ChatRun run;        // inside a folded run of calls: hidden with them
            if (!chat_run_find(p->seq, &run) || chat_part_open(run.key)) {
                chat_find_scope(slot, CHAT_SUB_HEAD, 0);
                h = chat_result_draw(p, ImVec2(pos.x, at), w, measure);
            }
        }
        if (h > 0.0f) y = at + h;
    }
    if (!texts && is_prompt) {
        const f32 at = y + (y > pos.y ? px(cm.gap * 0.4f) : 0.0f);
        const f32 ch = user_controls(m, false, show_unsend, ImVec2(pos.x, at), pos.x + w, measure, nullptr);
        if (ch > 0.0f) y = at + ch;
    }
    return y - pos.y;
}

// ---- assistant -----------------------------------------------------------------------------------------

static void copy_text(const ChatMsg* m) {
    Vec<char> out = {};
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        const u32 n = p->kind == PART_TEXT ? suggest_visible_len(p->text, p->text_len, false) : 0;
        if (!n) continue;
        if (out.count) vec_append(&out, "\n\n", 2);
        vec_append(&out, p->text, n);
    }
    vec_push(&out, '\0');
    if (out.data) ImGui::SetClipboardText(out.data);
    vec_free(&out);
}

static f32 footer(const ChatMsg* m, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    if (measure) return cm.small_h;
    // "Opus 5.5 · high · 1.2k in / 300 out · $0.02 · 08:50" (+ the stop reason when it isn't a normal end)
    FooterIn fi = {};
    fi.model = m->model && m->model[0] ? sessui_model_name(m->provider, m->account, m->model) : "";
    fi.effort = m->effort;
    fi.usage = m->usage;
    fi.cost_micro = m->provider != PROV_HARNESS && m->model ? cost_micro_usd(m->provider, m->model, &m->usage) : 0;
    fi.time_ms = m->time_ms;
    char line[320];
    ufmt_footer(&fi, line, sizeof(line));
    u32 n = (u32)strlen(line);
    static const char* const STOPS[] = { nullptr, nullptr, nullptr, "stopped at max tokens", "refused", "paused", "error", "cancelled" };
    if (m->stop < ARRAY_COUNT(STOPS) && STOPS[m->stop]) {
        if (n) str_append(line, sizeof(line), " \xC2\xB7 ");
        str_append(line, sizeof(line), STOPS[m->stop]);
        n = (u32)strlen(line);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 dim = col32(g_pal.on_surface_variant, 0.85f);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x, pos.y + px((cm.small_h - cm.small) * 0.5f)), dim, line);
    const f32 lw = text_width(g_fonts.regular, cm.small, line, line + strlen(line));
    const char* label = ICON_COPY;
    const f32 cw = px(cm.small_h);
    const ImVec2 cp(pos.x + lw + (n ? px(cm.small * 1.2f) : 0.0f), pos.y);
    if (cp.x + cw < pos.x + w) {
        ImGui::SetCursorScreenPos(cp);
        ImGui::PushID((void*)(uintptr_t)(m->part_count ? m->parts[0].key : 1));
        if (ImGui::InvisibleButton("##copy", ImVec2(cw, cm.small_h))) copy_text(m);
        const bool hov = ImGui::IsItemHovered();
        ImGui::PopID();
        if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_icon(dl, ImVec2(cp.x + cw * 0.5f, cp.y + cm.small_h * 0.5f), label, cm.small, hov ? col32(g_pal.on_surface) : dim);
        if (hov) ui_tooltip("Copy");
    }
    return cm.small_h;
}

// Pulsing dots while a reply streams.
static f32 typing(ImVec2 pos, bool measure) {
    const ChatMetrics cm = chat_metrics();
    if (!measure) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const f64 t = ImGui::GetTime();
        for (int i = 0; i < 3; ++i) {
            const f32 a = 0.35f + 0.65f * (0.5f + 0.5f * (f32)sin(t * 5.0 - i * 0.7));
            dl->AddCircleFilled(ImVec2(pos.x + px(cm.size * (0.3f + i * 0.6f)), pos.y + px(cm.line_h * 0.5f)), px(cm.size * 0.16f),
                                col32(g_pal.primary, a), 12);
        }
        app_wake_in(1.0 / 30.0);
    }
    return cm.line_h;
}

// Call ↔ result pairs inside the message (harness rows keep both in one message). pair[i] = partner or ~0u.
static const u32* message_pairs(const ChatMsg* m) {
    static Vec<ToolPairPart> in;
    static Vec<u32> pair;
    in.count = pair.count = 0;
    if (!vec_reserve(&in, m->part_count) || !vec_reserve(&pair, m->part_count)) return nullptr;
    for (u32 i = 0; i < m->part_count; ++i) in.data[i] = ToolPairPart{ m->parts[i].kind, m->parts[i].id };
    in.count = pair.count = m->part_count;
    tool_pair(in.data, in.count, pair.data);
    return pair.data;
}

const u32* chat_msg_pairs(const ChatMsg* m) { return message_pairs(m); }

static f32 assistant_msg(const ChatMsg* m, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const u32* pair = message_pairs(m);
    f32 y = pos.y;
    bool any = false, streaming_text = false;
    const f32 indent = px(cm.size * 0.9f);
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        chat_find_scope(i, CHAT_SUB_MAIN, 0);
        f32 at = any ? y + cm.gap : y;
        f32 h = 0.0f, x = pos.x, pw = w;
        // Tool calls in a row fold into a group row at the first call; open, the members follow it indented.
        ChatRun run;
        if (chat_run_find(p->seq, &run)) {
            const bool open = chat_part_open(run.key);
            if (p->seq == run.first) {
                const f32 hh = chat_run_draw(&run, ImVec2(pos.x, at), w, measure);
                y = at + hh;
                any = true;
                at = y + cm.gap;
            }
            if (!open) continue;
            x += indent;
            pw -= indent;
        }
        switch (p->kind) {
            case PART_TEXT: {
                chat_find_scope(i, CHAT_SUB_MAIN, 0);
                ChatPart shown = *p;        // without the suggested replies block (shown as buttons)
                shown.text_len = suggest_visible_len(p->text, p->text_len, m->live && p->open);
                if (shown.text_len) h = text_part(&shown, ImVec2(x, at), pw, measure);
                streaming_text = m->live && p->open;
                break;
            }
            case PART_THINKING:
                chat_find_scope(i, CHAT_SUB_HEAD, 0);
                h = thinking(p, m->live, ImVec2(x, at), pw, measure);
                break;
            case PART_TOOL_CALL: {
                chat_find_scope(i, CHAT_SUB_HEAD, 0);
                const ChatPart* res = pair && pair[i] != ~0u ? &m->parts[pair[i]] : nullptr;
                h = chat_tool_draw(p, res, m->live, ImVec2(x, at), pw, measure);
                break;
            }
            case PART_TOOL_RESULT:      // drawn in its call's row when the call exists (this message or earlier)
                if (!(pair && pair[i] != ~0u) && !chat_result_has_call(p->id)) {
                    chat_find_scope(i, CHAT_SUB_HEAD, 0);
                    h = chat_result_draw(p, ImVec2(x, at), pw, measure);
                }
                break;
            case PART_NOTICE:
                chat_find_scope(i, CHAT_SUB_MAIN, 0);
                h = notice(p, ImVec2(x, at), pw, measure);
                break;
            case PART_IMAGE:
                if (is_thumb(p, pw, measure)) {
                    const u32 e = thumb_run_end(m, i, pw, measure);
                    h = thumb_rows(p, e - i, ImVec2(x, at), pw, measure, false);
                    i = e - 1;
                    break;
                }
                chat_find_scope(i, CHAT_SUB_ATTACHMENT, 0);
                h = attachment(p, ImVec2(x, at), pw, measure, false);
                break;
            case PART_DOCUMENT:
                chat_find_scope(i, CHAT_SUB_ATTACHMENT, 0);
                h = attachment(p, ImVec2(x, at), pw, measure, false);
                break;
            default: break;
        }
        if (h > 0.0f) {
            y = at + h;
            any = true;
        }
    }
    if (m->live && m->stop == STOP_NONE && chat_running() && !streaming_text) {
        y = (any ? y + px(cm.gap * 0.5f) : y);
        y += typing(ImVec2(pos.x, y), measure);
        any = true;
    }
    if (!m->live && chat_footer_shown(m->stop, m->model, m->usage.output)) {
        y += any ? px(cm.gap * 0.6f) : 0.0f;
        y += footer(m, ImVec2(pos.x, y), w, measure);
    }
    return y - pos.y;
}

f32 chat_msg_draw(const ChatMsg* m, ImVec2 pos, f32 width, bool measure) {
    chat_find_begin_msg(m->index, measure);
    const f32 h = m->role == ROLE_USER ? user_msg(m, pos, width, measure) : assistant_msg(m, pos, width, measure);
    chat_find_end_msg();
    return h;
}
