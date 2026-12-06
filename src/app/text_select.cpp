// Mouse text selection in the chat list (app/text_select.h): mouse handling, highlight and copy. The layout calls
// textsel_piece for every piece it draws; order and joining are text/text_sel.h.
#include "app/text_select.h"
#include "app/app.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "text/text_sel.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <windows.h>

namespace {
struct TextSel {
    u64 key;                    // content identity
    SelPoint anchor, focus;     // content space; equal = nothing selected
    ImGuiWindow* win;           // the view while between begin / end, else null
    ImVec2 origin;              // screen position of content (0, 0) this frame
    bool dragging;              // left button held since a press in the view
    bool word_pick;             // a double click: the word under `pick` becomes the selection while drawing
    SelPoint pick;
    bool collect;               // this frame copies
    bool copy_next;
    bool preview_valid;
    SelText text;
    SelText preview;
};
}  // namespace

static TextSel s_sel;
static char s_dev_copy[MAX_PATH];       // dev: ADE_CHAT_COPY=<file> gets copies instead of the clipboard

APP_HOOK(textsel_dev_init, HOOK_INIT) {
    const DWORD n = GetEnvironmentVariableA("ADE_CHAT_COPY", s_dev_copy, sizeof(s_dev_copy));
    if (!n || n >= sizeof(s_dev_copy)) s_dev_copy[0] = 0;
}

bool textsel_has() { return s_sel.anchor.x != s_sel.focus.x || s_sel.anchor.y != s_sel.focus.y; }
void textsel_clear() {
    s_sel.focus = s_sel.anchor;
    s_sel.preview_valid = false;
}
bool textsel_selected_line(char* out, u32 cap) {
    if (!out || !cap || !textsel_has() || !s_sel.preview_valid) return false;
    const char* s = sel_text_finish(&s_sel.preview);
    if (!s || !s[0]) return false;
    const size_t n = strlen(s);
    if (n >= cap) return false;
    for (size_t i = 0; i < n; ++i)
        if (s[i] == '\n' || s[i] == '\r') return false;
    memcpy(out, s, n + 1);
    return true;
}
void textsel_copy() {
    s_sel.copy_next = true;
    app_wake_in(0.0);
}
bool textsel_collecting() { return s_sel.collect && s_sel.win; }

void textsel_range(f32* y0, f32* y1) {
    *y0 = s_sel.anchor.y < s_sel.focus.y ? s_sel.anchor.y : s_sel.focus.y;
    *y1 = s_sel.anchor.y < s_sel.focus.y ? s_sel.focus.y : s_sel.anchor.y;
}

bool textsel_begin(u64 key, ImVec2 origin) {
    TextSel* s = &s_sel;
    if (s->key != key) {
        s->key = key;
        s->anchor = s->focus = {};
        s->dragging = s->word_pick = false;
    }
    s->win = ImGui::GetCurrentWindow();
    s->origin = origin;
    const ImGuiIO& io = ImGui::GetIO();
    const SelPoint m = { io.MousePos.x - origin.x, io.MousePos.y - origin.y };
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
        s->anchor = s->focus = m;
        s->dragging = true;
        s->word_pick = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        s->pick = m;
    }
    if (s->dragging) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            s->dragging = false;
            if (s_dev_copy[0] && textsel_has()) s->copy_next = true;
        } else {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) s->focus = m;
            ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
        }
    }
    const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !io.WantTextInput;
    if (focused && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) textsel_clear();
    const bool key_copy = focused && (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C) || ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Insert));
    s->collect = (s->copy_next || key_copy) && textsel_has();
    s->copy_next = false;
    if (s->collect) sel_text_reset(&s->text);
    sel_text_reset(&s->preview);
    s->preview_valid = false;
    return s->collect;
}

static void dev_write(const char* text) {
    FILE* f = fopen(s_dev_copy, "wb");
    if (!f) return;
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

void textsel_end() {
    TextSel* s = &s_sel;
    if (s->collect) {
        if (const char* text = sel_text_finish(&s->text)) {
            if (s_dev_copy[0]) dev_write(text);
            else ImGui::SetClipboardText(text);
        }
        s->collect = false;
    }
    s->preview_valid = textsel_has() && s->preview.any;
    s->word_pick = false;       // a double click off the text picks nothing
    // Dragging past the top / bottom edge scrolls (faster further out); ImGui applies it at the next Begin.
    if (s->dragging && s->win) {
        const f32 my = ImGui::GetIO().MousePos.y, top = s->win->InnerRect.Min.y, bottom = s->win->InnerRect.Max.y;
        const f32 d = my < top ? my - top : my > bottom ? my - bottom : 0.0f;
        if (d != 0.0f) {
            const f32 step = d * 0.5f;
            ImGui::SetScrollY(s->win->Scroll.y + (step > 60.0f ? 60.0f : step < -60.0f ? -60.0f : step));
            app_wake_in(1.0 / 60.0);
        }
    }
    s->win = nullptr;
}

// x of byte `at` of [b, e) laid out from x with the flow's advances.
static f32 advance_to(ImFontBaked* bk, f32 space, const char* b, const char* at, f32 x) {
    for (const char* p = b; p < at;) {
        unsigned c = (u8)*p;
        int n = 1;
        if (c >= 0x80) n = ImTextCharFromUtf8(&c, p, at);
        if (n < 1) n = 1;
        x += c == '\t' ? space * 4.0f : bk->GetCharAdvance((ImWchar)c);
        p += n;
    }
    return x;
}

void textsel_piece(const MdFlow* f, const MdRun* r, const char* b, const char* e, f32 x) {
    TextSel* s = &s_sel;
    if (!s->win || ImGui::GetCurrentWindow() != s->win || b >= e) return;
    const f32 ox = s->origin.x, oy = s->origin.y;
    const f32 y0 = f->y - oy, y1 = y0 + f->line_h;     // the line, content space
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool mouse_line = mouse.y >= f->y && mouse.y < f->y + f->line_h;
    const bool pick_line = s->word_pick && s->pick.y >= y0 && s->pick.y < y1;
    f32 sy0, sy1;
    textsel_range(&sy0, &sy1);
    const bool sel_line = textsel_has() && y1 > sy0 && y0 <= sy1;
    if (!mouse_line && !pick_line && !sel_line) return;
    ImFontBaked* bk = r->font->GetFontBaked(r->size);
    const f32 space = bk->GetCharAdvance(' ');
    if (pick_line) {
        const f32 px_ = s->pick.x + ox;
        f32 gx = x;
        for (const char* p = b; p < e;) {
            unsigned c = (u8)*p;
            int n = 1;
            if (c >= 0x80) n = ImTextCharFromUtf8(&c, p, e);
            if (n < 1) n = 1;
            const f32 adv = c == '\t' ? space * 4.0f : bk->GetCharAdvance((ImWchar)c);
            if (px_ >= gx && px_ < gx + adv) {
                u32 ws, we;
                sel_word_bounds(b, e, (u32)(p - b), &ws, &we);
                const f32 mid = (y0 + y1) * 0.5f;
                s->anchor = { advance_to(bk, space, b, b + ws, x) - ox, mid };
                s->focus = { advance_to(bk, space, b, b + we, x) - ox, mid };
                s->word_pick = false;
                break;
            }
            gx += adv;
            p += n;
        }
    }
    textsel_range(&sy0, &sy1);      // the pick may have moved it
    const bool selecting = textsel_has() && y1 > sy0 && y0 <= sy1;
    const char* sb = nullptr;
    const char* se = nullptr;
    f32 sx0 = 0.0f, sx1 = 0.0f, gx = x;
    for (const char* p = b; p < e;) {
        unsigned c = (u8)*p;
        int n = 1;
        if (c >= 0x80) n = ImTextCharFromUtf8(&c, p, e);
        if (n < 1) n = 1;
        const f32 adv = c == '\t' ? space * 4.0f : bk->GetCharAdvance((ImWchar)c);
        if (selecting && sel_glyph_in(s->anchor, s->focus, y0, y1, gx + adv * 0.5f - ox)) {
            if (!sb) {
                sb = p;
                sx0 = gx;
            }
            se = p + n;
            sx1 = gx + adv;
        }
        gx += adv;
        p += n;
    }
    if (mouse_line && mouse.x >= x && mouse.x < gx && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive())
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    if (!sb) return;
    f->dl->AddRectFilled(ImVec2(sx0, f->y), ImVec2(sx1, f->y + f->line_h), ImGui::GetColorU32(ImGuiCol_TextSelectedBg));
    if (s->collect) sel_text_add(&s->text, sb, se, sx0 - ox, sx1 - ox, y0, y1, f->wrap, space);
    if (s->preview.buf.count < 256) sel_text_add(&s->preview, sb, se, sx0 - ox, sx1 - ox, y0, y1, f->wrap, space);
}
