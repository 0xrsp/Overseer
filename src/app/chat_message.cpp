// One chat message (app/chat_internal.h): user bubble, assistant parts (markdown, thinking, tool rows, notices,
// attachments), live indicator and footer. Measure and draw share the code: measure == true draws nothing.
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/ui_widgets.h"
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
    if (measure) return false;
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
    dl->AddText(g_fonts.regular, cm.small, ImVec2(pos.x + aw, pos.y + px((h - cm.small) * 0.5f) - 1), col, label);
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
    if (fold_header(p->key, label, open, pos, cm.small_h, col32(g_pal.on_surface_variant), measure)) chat_part_toggle(p->key);
    f32 y = pos.y + cm.small_h;
    if (open && p->text_len && !redacted) {
        y += px(cm.gap * 0.5f);
        const f32 indent = px(cm.size * 0.9f);
        MdDrawOpts o = {};
        o.color = theme_mix(g_pal.on_surface, g_pal.on_surface_variant, 0.75f);
        o.scale = 0.93f;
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

static f32 attachment(const ChatPart* p, ImVec2 pos, f32 w, bool measure, bool right) {
    const ChatMetrics cm = chat_metrics();
    char label[200];
    snprintf(label, sizeof(label), "%s  %s", p->kind == PART_IMAGE ? "Image" : "Document", p->name && p->name[0] ? p->name : p->text);
    const f32 tw = text_width(g_fonts.regular, cm.small, label, label + strlen(label));
    const f32 cw = tw + 2 * cm.pad < w ? tw + 2 * cm.pad : w, h = cm.small_h + px(cm.pad * 0.5f);
    if (!measure) {
        const f32 x = right ? pos.x + w - cw : pos.x;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(x, pos.y), ImVec2(x + cw, pos.y + h), col32(g_pal.container), px(cm.size * 0.5f));
        dl->PushClipRect(ImVec2(x, pos.y), ImVec2(x + cw - cm.pad * 0.5f, pos.y + h), true);
        dl->AddText(g_fonts.regular, cm.small, ImVec2(x + cm.pad, pos.y + px((h - cm.small) * 0.5f)), col32(g_pal.on_surface_variant), label);
        dl->PopClipRect();
    }
    return h;
}

// ---- user ----------------------------------------------------------------------------------------------

static f32 user_msg(const ChatMsg* m, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const f32 pad_x = cm.pad, pad_y = px(cm.pad * 0.7f);
    const f32 max_inner = px(w * 0.8f) - 2 * pad_x;
    f32 text_h = 0.0f, inner = 0.0f;
    u32 texts = 0;
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        if (p->kind != PART_TEXT) continue;
        f32 mw = 0.0f;
        text_h += text_part(p, ImVec2(0, 0), max_inner, true, nullptr, &mw) + (texts ? cm.gap : 0.0f);
        if (mw > inner) inner = mw;
        ++texts;
    }
    f32 y = pos.y;
    if (texts) {
        inner = px(inner + 2.0f) < max_inner ? px(inner + 2.0f) : max_inner;
        const f32 bw = inner + 2 * pad_x, bh = text_h + 2 * pad_y, bx = pos.x + w - bw;
        if (!measure) {
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(bx, y), ImVec2(bx + bw, y + bh), col32(g_pal.bubble), px(cm.size * 1.1f));
            f32 ty = y + pad_y;
            u32 k = 0;
            for (u32 i = 0; i < m->part_count; ++i) {
                const ChatPart* p = &m->parts[i];
                if (p->kind != PART_TEXT) continue;
                if (k++) ty += cm.gap;
                ty += text_part(p, ImVec2(bx + pad_x, ty), inner, false);
            }
            if (m->index != ~0u && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(bx, y), ImVec2(bx + bw, y + bh)) &&
                ImGui::IsMouseReleased(ImGuiMouseButton_Right))
                chat_msg_menu_request(m->index);
        }
        y += bh;
    }
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        f32 h = 0.0f;
        const f32 at = y + (y > pos.y ? cm.gap * 0.6f : 0.0f);
        if (p->kind == PART_IMAGE || p->kind == PART_DOCUMENT) h = attachment(p, ImVec2(pos.x, at), w, measure, true);
        else if (p->kind == PART_NOTICE) h = notice(p, ImVec2(pos.x, at), w, measure);
        else if (p->kind == PART_TOOL_RESULT && !chat_result_has_call(p->id)) h = chat_result_draw(p, ImVec2(pos.x, at), w, measure);
        if (h > 0.0f) y = at + h;
    }
    return y - pos.y;
}

// ---- assistant -----------------------------------------------------------------------------------------

static void copy_text(const ChatMsg* m) {
    Vec<char> out = {};
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        if (p->kind != PART_TEXT) continue;
        if (out.count) vec_append(&out, "\n\n", 2);
        vec_append(&out, p->text, p->text_len);
    }
    vec_push(&out, '\0');
    if (out.data) ImGui::SetClipboardText(out.data);
    vec_free(&out);
}

static f32 footer(const ChatMsg* m, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    if (measure) return cm.small_h;
    char line[256], in[16], out[16];
    u32 n = 0;
    auto add = [&](const char* s) {
        if (n && n < sizeof(line)) n += (u32)snprintf(line + n, sizeof(line) - n, "  \xC2\xB7  ");
        if (n < sizeof(line)) n += (u32)snprintf(line + n, sizeof(line) - n, "%s", s);
    };
    line[0] = 0;
    if (m->model && m->model[0]) add(m->model);
    if (m->usage.input || m->usage.output) {
        char tok[64];
        chat_fmt_tokens(in, sizeof(in), m->usage.input + m->usage.cache_read + m->usage.cache_write);
        chat_fmt_tokens(out, sizeof(out), m->usage.output);
        snprintf(tok, sizeof(tok), "%s in / %s out", in, out);
        add(tok);
    }
    if (m->time_ms) {
        const time_t t = (time_t)(m->time_ms / 1000);
        struct tm lt;
        if (!localtime_s(&lt, &t)) {
            char hm[16];
            strftime(hm, sizeof(hm), "%H:%M", &lt);
            add(hm);
        }
    }
    static const char* const STOPS[] = { nullptr, nullptr, nullptr, "stopped at max tokens", "refused", "paused", "error", "cancelled" };
    if (m->stop < ARRAY_COUNT(STOPS) && STOPS[m->stop]) add(STOPS[m->stop]);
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
        if (hov) dl->AddRectFilled(cp, ImVec2(cp.x + cw, cp.y + cm.small_h), col32(g_pal.on_surface, 0.08f), px(cw * 0.25f));
        ui_icon(dl, ImVec2(cp.x + cw * 0.5f, cp.y + cm.small_h * 0.5f), label, cm.small, hov ? col32(g_pal.on_surface) : dim);
        if (hov) ImGui::SetTooltip("Copy");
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

static f32 assistant_msg(const ChatMsg* m, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    f32 y = pos.y;
    bool any = false, streaming_text = false;
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        const f32 at = any ? y + cm.gap : y;
        f32 h = 0.0f;
        switch (p->kind) {
            case PART_TEXT:
                if (p->text_len) h = text_part(p, ImVec2(pos.x, at), w, measure);
                streaming_text = m->live && p->open;
                break;
            case PART_THINKING: h = thinking(p, m->live, ImVec2(pos.x, at), w, measure); break;
            case PART_TOOL_CALL: h = chat_tool_draw(p, m->live, ImVec2(pos.x, at), w, measure); break;
            case PART_TOOL_RESULT:
                if (!chat_result_has_call(p->id)) h = chat_result_draw(p, ImVec2(pos.x, at), w, measure);
                break;
            case PART_NOTICE: h = notice(p, ImVec2(pos.x, at), w, measure); break;
            case PART_IMAGE:
            case PART_DOCUMENT: h = attachment(p, ImVec2(pos.x, at), w, measure, false); break;
            default: break;
        }
        if (h > 0.0f) {
            y = at + h;
            any = true;
        }
    }
    if (m->live && m->stop == STOP_NONE && chat_running() && !streaming_text) {
        y = (any ? y + cm.gap * 0.5f : y);
        y += typing(ImVec2(pos.x, y), measure);
        any = true;
    }
    if (!m->live && m->stop != STOP_TOOL_USE && ((m->model && m->model[0]) || m->usage.output || m->stop > STOP_TOOL_USE)) {
        y += any ? px(cm.gap * 0.6f) : 0.0f;
        y += footer(m, ImVec2(pos.x, y), w, measure);
    }
    return y - pos.y;
}

f32 chat_msg_draw(const ChatMsg* m, ImVec2 pos, f32 width, bool measure) {
    return m->role == ROLE_USER ? user_msg(m, pos, width, measure) : assistant_msg(m, pos, width, measure);
}
