// Run-based line layout (app/md_flow.h) + the plain / code text helpers and link opening of app/md_render.h.
#include "app/md_flow.h"
#include "app/text_select.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "text/text_sel.h"
#include "imgui_internal.h"
#include <windows.h>
#include <shellapi.h>
#include <string.h>

namespace {
struct LinkHover {
    const void* owner;
    u32 link;
    int frame;
};
}  // namespace

static LinkHover s_hover, s_hover_prev;     // this frame / last frame

ImU32 col32(ImVec4 c, f32 alpha) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }

f32 text_width(ImFont* font, f32 size, const char* b, const char* e) {
    return font->CalcTextSizeA(size, FLT_MAX, -1.0f, b, e).x;
}

f32 font_ascent(ImFont* font, f32 size) { return font->GetFontBaked(size)->Ascent; }

void flow_begin(MdFlow* f, ImDrawList* dl, f32 x0, f32 x1, f32 y, f32 size, f32 line_factor) {
    f->dl = dl;
    f->x0 = x0;
    f->x1 = x1 > x0 + 8.0f ? x1 : x0 + 8.0f;
    f->x = x0;
    f->y = y;
    f->line_h = px(size * line_factor);
    f->base = px((f->line_h - size) * 0.5f + font_ascent(g_fonts.regular, size));
    f->max_x = x0;
    f->empty_line = true;
    f->wrap = SEL_LINE_NEW;
}

void flow_newline(MdFlow* f) {
    f->x = f->x0;
    f->y += f->line_h;
    f->empty_line = true;
    f->wrap = SEL_LINE_NEW;
}

static void wrap_line(MdFlow* f, u8 how) {
    flow_newline(f);
    f->wrap = how;
}

f32 flow_clip_top(ImDrawList* dl) { return textsel_collecting() ? -FLT_MAX : dl->GetClipRectMin().y; }
f32 flow_clip_bottom(ImDrawList* dl) { return textsel_collecting() ? FLT_MAX : dl->GetClipRectMax().y; }

f32 flow_end(MdFlow* f) { return f->y + f->line_h; }

static int roll_hover() {
    const int frame = ImGui::GetFrameCount();
    if (s_hover.frame != frame) {
        s_hover_prev = s_hover;
        s_hover = { nullptr, 0, frame };
    }
    return frame;
}

bool flow_link_hovered(const void* owner, u32 link) {
    const int frame = roll_hover();
    return s_hover_prev.owner == owner && s_hover_prev.link == link && s_hover_prev.frame == frame - 1;
}

static void link_piece(MdFlow* f, const MdRun* r, f32 x, f32 w) {
    const int frame = roll_hover();
    const ImVec2 m = ImGui::GetIO().MousePos;
    if (m.x < x || m.x >= x + w || m.y < f->y || m.y >= f->y + f->line_h) return;
    if (!ImGui::IsWindowHovered() || ImGui::IsAnyItemActive()) return;
    s_hover = { r->link_owner, r->link, frame };
    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    char tip[512];
    const u32 n = r->url_len < sizeof(tip) - 1 ? r->url_len : (u32)sizeof(tip) - 1;
    memcpy(tip, r->url, n);
    tip[n] = 0;
    const bool https = n >= 8 && !_strnicmp(tip, "https://", 8);
    ui_tooltip(https ? "%s" : "%s\n(only https:// links open)", tip);
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) md_open_url(r->url, r->url_len);
}

static void piece(MdFlow* f, const MdRun* r, const char* b, const char* e, f32 w) {
    const char* t = e;
    while (t > b && t[-1] == ' ') --t;
    if (t == b) {           // only spaces: nothing to draw, but they can be selected
        if (f->dl) textsel_piece(f, r, b, e, f->x);
        return;
    }
    f->empty_line = false;
    const f32 trimmed = t == e ? w : text_width(r->font, r->size, b, t);
    if (f->x + trimmed > f->max_x) f->max_x = f->x + trimmed;
    if (!f->dl) return;
    ImDrawList* dl = f->dl;
    const f32 base = f->y + f->base;
    const f32 x = f->x;
    if (r->bg) {
        const f32 pad = px(r->size * 0.22f);
        dl->AddRectFilled(ImVec2(x - pad, f->y + px(f->line_h * 0.08f)), ImVec2(x + trimmed + pad, f->y + f->line_h - px(f->line_h * 0.08f)),
                          r->bg, 3.0f);
    }
    textsel_piece(f, r, b, e, x);
    bool underline = false;
    if (r->link) {
        link_piece(f, r, x, trimmed);
        underline = flow_link_hovered(r->link_owner, r->link);
    }
    const ImVec2 pos(x, base - font_ascent(r->font, r->size));
    const int v0 = dl->VtxBuffer.Size;
    dl->AddText(r->font, r->size, pos, r->color, b, t);
    if (r->italic)      // synthesized italic: shear the glyph quads around the baseline
        for (int i = v0; i < dl->VtxBuffer.Size; ++i) dl->VtxBuffer.Data[i].pos.x += (base - dl->VtxBuffer.Data[i].pos.y) * 0.2f;
    const f32 thick = r->size >= 20.0f ? 2.0f : 1.0f;
    if (r->strike) {
        const f32 sy = px(base - r->size * 0.3f);
        dl->AddRectFilled(ImVec2(x, sy), ImVec2(x + trimmed, sy + thick), r->color);
    }
    if (underline) {
        const f32 uy = px(base + r->size * 0.12f);
        dl->AddRectFilled(ImVec2(x, uy), ImVec2(x + trimmed, uy + thick), r->color);
    }
}

void flow_text(MdFlow* f, const MdRun* r, const char* b, const char* e) {
    ImFontBaked* bk = r->font->GetFontBaked(r->size);
    const f32 space = bk->GetCharAdvance(' ');
    while (b < e) {
        const f32 avail = f->x1 - f->x;
        const char* p = b;
        const char* brk = nullptr;      // last break opportunity (start of a space run)
        f32 w = 0.0f, brk_w = 0.0f;
        bool overflow = false;
        while (p < e) {
            unsigned c = (u8)*p;
            int n = 1;
            if (c >= 0x80) n = ImTextCharFromUtf8(&c, p, e);
            if (n < 1) n = 1;
            const f32 adv = c == '\t' ? space * 4.0f : bk->GetCharAdvance((ImWchar)c);
            if (c == ' ' || c == '\t') {
                if (p > b && p[-1] != ' ' && p[-1] != '\t') { brk = p; brk_w = w; }
            } else if (w + adv > avail + 0.5f) {
                overflow = true;
                break;
            }
            w += adv;
            p += n;
        }
        if (!overflow) {
            piece(f, r, b, e, w);
            f->x += w;
            return;
        }
        if (brk) {
            piece(f, r, b, brk, brk_w);
            wrap_line(f, SEL_WRAP_SPACE);
            b = brk;
            while (b < e && (*b == ' ' || *b == '\t')) ++b;
            continue;
        }
        if (!f->empty_line) {       // the word may fit on a fresh line
            wrap_line(f, SEL_WRAP_SPACE);
            continue;
        }
        if (p == b) {               // not even one character fits: take one anyway
            unsigned c = (u8)*p;
            int n = c >= 0x80 ? ImTextCharFromUtf8(&c, p, e) : 1;
            p += n < 1 ? 1 : n;
            w = text_width(r->font, r->size, b, p);
        }
        piece(f, r, b, p, w);
        wrap_line(f, SEL_WRAP_CHAR);
        b = p;
    }
}

// ---- md_render.h helpers -------------------------------------------------------------------------------

f32 md_body_size() { return px(ImGui::GetFontSize()); }

bool md_open_url(const char* url, u32 len) {
    if (len < 9 || len > 2048 || _strnicmp(url, "https://", 8)) return false;
    char u8buf[2049];
    for (u32 i = 0; i < len; ++i)
        if ((u8)url[i] <= ' ' || url[i] == '"') return false;      // no spaces / control chars / quotes
    memcpy(u8buf, url, len);
    u8buf[len] = 0;
    wchar_t w[2049];
    if (!wide_from_utf8(w, 2049, u8buf)) return false;
    return (INT_PTR)ShellExecuteW(nullptr, L"open", w, nullptr, nullptr, SW_SHOWNORMAL) > 32;
}

f32 md_draw_plain(const char* text, u32 len, ImFont* font, f32 size, ImU32 color, ImVec2 pos, f32 width, bool measure_only, f32* max_w) {
    MdFlow f;
    flow_begin(&f, measure_only ? nullptr : ImGui::GetWindowDrawList(), pos.x, pos.x + width, pos.y, size, 1.4f);
    f.base = px((f.line_h - size) * 0.5f + font_ascent(font, size));
    MdRun r = {};
    r.font = font;
    r.size = size;
    r.color = color;
    const char* p = text;
    const char* e = text + len;
    const f32 clip_bottom = measure_only ? 0.0f : flow_clip_bottom(ImGui::GetWindowDrawList());
    while (p < e) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(e - p));
        const char* le = nl ? nl : e;
        const char* ce = le > p && le[-1] == '\r' ? le - 1 : le;
        if (f.dl && f.y > clip_bottom) f.dl = nullptr;     // below the clip rect: measure only
        flow_text(&f, &r, p, ce);
        if (!nl) break;
        flow_newline(&f);
        p = nl + 1;
    }
    if (max_w) *max_w = f.max_x - pos.x;
    return flow_end(&f) - pos.y;
}

f32 md_draw_code(const char* text, u32 len, u8 lang, f32 size, ImVec2 pos, f32 width, bool measure_only) {
    static Vec<HlSpan> spans;
    spans.count = 0;
    if (lang) hl_tokenize(lang, text, len, &spans);
    MdFlow f;
    ImDrawList* dl = measure_only ? nullptr : ImGui::GetWindowDrawList();
    flow_begin(&f, dl, pos.x, pos.x + width, pos.y, size, 1.4f);
    f.base = px((f.line_h - size) * 0.5f + font_ascent(g_fonts.mono, size));
    MdRun r = {};
    r.font = g_fonts.mono;
    r.size = size;
    const f32 clip_top = dl ? flow_clip_top(dl) - f.line_h : 0.0f, clip_bottom = dl ? flow_clip_bottom(dl) : 0.0f;
    u32 i = 0, si = 0;
    while (i < len) {
        u32 e = i;
        while (e < len && text[e] != '\n') ++e;
        u32 ce = e > i && text[e - 1] == '\r' ? e - 1 : e;
        f.dl = dl && f.y >= clip_top && f.y <= clip_bottom ? dl : nullptr;
        u32 k = i;
        while (k < ce) {
            while (si < spans.count && spans.data[si].start + spans.data[si].len <= k) ++si;
            u32 run_end = ce;
            u8 cls = HL_TEXT;
            if (si < spans.count && spans.data[si].start <= k) {
                cls = spans.data[si].cls;
                run_end = spans.data[si].start + spans.data[si].len;
                if (run_end > ce) run_end = ce;
            } else if (si < spans.count && spans.data[si].start < ce) {
                run_end = spans.data[si].start;
            }
            r.color = col32(g_pal.syntax[cls < 16 ? cls : 0]);
            flow_text(&f, &r, text + k, text + run_end);
            k = run_end;
        }
        if (e >= len) break;
        flow_newline(&f);
        i = e + 1;
    }
    return flow_end(&f) - pos.y;
}
