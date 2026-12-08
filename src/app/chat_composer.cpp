// Chat composer (app/chat_internal.h): a framed box with the attachment chips, the multi-line input (Enter sends,
// Shift+Enter adds a line), the attach button, the [account] [model] [effort] [mode] dropdowns and Send / Stop.
// Typing "/" lists the slash commands, then the values of the argument (session_ui_slash.h; arrows pick, Tab
// completes, Enter applies); they are run on send by the session wiring. Attachments come from the attach button, paste and drops (chat_attach.cpp).
#include "agent/attach.h"
#include "app/image_preview.h"
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/demo_transcript.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/session_ui_slash.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include "zc/timer.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static Vec<char> s_input;       // NUL-terminated
static bool s_refocus;
static ImGuiID s_input_id;      // the input's item id (last drawn)

static void ensure_input() {
    if (!s_input.cap && vec_reserve(&s_input, 256)) {
        s_input.data[0] = 0;
        s_input.count = 1;
    }
}

// ---- slash popup: command names while typing one, then the values of its argument -------------------------

namespace {
struct SlashItem {
    char label[112];
    char hint[112];         // dim text right of the label
    char line[192];         // the input after picking it
    u8 cmd;
    bool value;             // an argument value (picking runs the command), else a command name (completes)
    bool current;
};
}

constexpr u32 SLASH_ITEMS_MAX = 128;
constexpr u32 SLASH_ROWS = 10;          // visible rows; the list scrolls with the pick
static SlashItem s_items[SLASH_ITEMS_MAX];
static SlashArg s_args[SLASH_ITEMS_MAX];
static u32 s_pick;                      // highlighted item (arrow keys)
static u64 s_pick_text;                 // hash of the input s_pick belongs to
static bool s_cursor_end;               // move the caret to the end once the input is active

static void send();

static u64 text_hash(const char* t) {
    u64 h = 14695981039346656037ull;
    for (; t && *t; ++t) h = (h ^ (u8)*t) * 1099511628211ull;
    return h;
}

// Fills s_items for `text`; returns the count (0 = no popup).
static u32 slash_items(const char* text) {
    if (!chat_state()->send_fn || !text) return 0;
    u8 m[SLASH_COUNT];
    const u32 nc = slash_matches(text, m, SLASH_COUNT);
    for (u32 i = 0; i < nc; ++i) {
        const SlashInfo* info = slash_info(m[i]);
        SlashItem* it = &s_items[i];
        snprintf(it->label, sizeof(it->label), "/%s %s", info->name, info->args);
        str_copy(it->hint, sizeof(it->hint), info->help);
        snprintf(it->line, sizeof(it->line), "/%s ", info->name);
        it->cmd = m[i];
        it->value = it->current = false;
    }
    if (nc) return nc;
    u8 cmd;
    const char* partial;
    if (!slash_arg_typing(text, &cmd, &partial)) return 0;
    const u32 na = sessui_slash_args(chat_session_current(), cmd, s_args, SLASH_ITEMS_MAX);
    u32 order[SLASH_ITEMS_MAX];
    const u32 n = slash_arg_filter(partial, s_args, na, order);
    for (u32 i = 0; i < n; ++i) {
        const SlashArg* a = &s_args[order[i]];
        SlashItem* it = &s_items[i];
        str_copy(it->label, sizeof(it->label), a->label);
        snprintf(it->hint, sizeof(it->hint), "%s%s%s", a->hint, a->hint[0] && a->current ? "  \xC2\xB7  " : "", a->current ? "current" : "");
        snprintf(it->line, sizeof(it->line), "/%s %s", slash_info(cmd)->name, a->value);
        it->cmd = cmd;
        it->value = true;
        it->current = a->current;
    }
    return n;
}

static const SlashItem* picked(u32 n) { return n ? &s_items[s_pick < n ? s_pick : 0] : nullptr; }

// Picking an item (Enter / click): a command name completes ("/model " lists the models next), a value runs the
// command. Enter on a command typed out in full that has no value list ("/clear") isn't a pick: it's sent.
static bool slash_accept(u32 n, bool enter) {
    const SlashItem* it = picked(n);
    if (!it) return false;
    if (!it->value && enter && slash_parse(s_input.data, nullptr, 0) == it->cmd &&
        !sessui_slash_args(chat_session_current(), it->cmd, s_args, SLASH_ITEMS_MAX))
        return false;
    chat_set_input(it->line);
    if (it->value) send();
    return true;
}

static int resize_cb(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        if (vec_reserve(&s_input, (u32)d->BufSize)) s_input.count = (u32)d->BufTextLen + 1;
        d->Buf = s_input.data;
        d->BufSize = (int)(s_input.cap < (u32)d->BufSize ? s_input.cap : (u32)d->BufSize);
    } else if (d->EventFlag == ImGuiInputTextFlags_CallbackCompletion) {     // Tab: complete the picked item
        if (const SlashItem* it = picked(slash_items(d->Buf))) {
            char line[sizeof(it->line)];
            str_copy(line, sizeof(line), it->line);
            d->DeleteChars(0, d->BufTextLen);
            d->InsertChars(0, line);
        }
    } else if (d->EventFlag == ImGuiInputTextFlags_CallbackAlways && s_cursor_end) {
        s_cursor_end = false;
        d->CursorPos = d->SelectionStart = d->SelectionEnd = d->BufTextLen;
    }
    return 0;
}

// Before the input reads its keys: Up / Down move the pick while the popup is open (the input doesn't see them).
static void slash_keys() {
    const u64 h = text_hash(s_input.data);
    if (h != s_pick_text) {
        s_pick_text = h;
        s_pick = 0;
    }
    if (!s_input_id || ImGui::GetActiveID() != s_input_id) return;
    const bool up = ImGui::IsKeyPressed(ImGuiKey_UpArrow), down = ImGui::IsKeyPressed(ImGuiKey_DownArrow);
    if (!up && !down) return;
    const u32 n = slash_items(s_input.data);
    if (!n) return;
    s_pick = down ? (s_pick + 1) % n : (s_pick + n - 1) % n;
    ImGui::SetKeyOwner(up ? ImGuiKey_UpArrow : ImGuiKey_DownArrow, ImGui::GetID("##slash_keys"), ImGuiInputFlags_LockThisFrame);
}

// The popup above the composer while it has items; a click picks.
static void slash_popup(ImVec2 above, bool input_active) {
    const u32 n = slash_items(s_input.data);
    static bool s_hovered;
    if (!n || (!input_active && !s_hovered)) {
        s_hovered = false;
        return;
    }
    if (s_pick >= n) s_pick = 0;
    const u32 first = s_pick >= SLASH_ROWS ? s_pick - SLASH_ROWS + 1 : 0;
    const u32 last = first + SLASH_ROWS < n ? first + SLASH_ROWS : n;
    ImGui::SetNextWindowPos(above, ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    const ImGuiWindowFlags wf = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, g_pal.container_high);
    if (ImGui::Begin("##slash_cmds", nullptr, wf)) {
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        f32 label_w = 0.0f;
        for (u32 i = first; i < last; ++i) {
            const f32 w = ImGui::CalcTextSize(s_items[i].label).x;
            if (w > label_w) label_w = w;
        }
        const f32 hint_x = ImGui::GetStyle().WindowPadding.x + label_w + ImGui::GetFontSize() * 1.5f;
        i32 clicked = -1;
        if (first) ImGui::TextDisabled("\xE2\x86\x91 %u more", first);
        for (u32 i = first; i < last; ++i) {
            const SlashItem* it = &s_items[i];
            ImGui::PushID((int)i);
            if (ui_selectable(it->label, i == s_pick)) clicked = (i32)i;
            if (it->hint[0]) {
                ImGui::SameLine(hint_x);
                ImGui::TextDisabled("%s", it->hint);
            }
            ImGui::PopID();
        }
        if (last < n) ImGui::TextDisabled("\xE2\x86\x93 %u more", n - last);
        ImGui::TextDisabled(s_items[0].value ? "\xE2\x86\x91\xE2\x86\x93 select \xC2\xB7 Tab completes \xC2\xB7 Enter applies"
                                             : "\xE2\x86\x91\xE2\x86\x93 select \xC2\xB7 Tab completes \xC2\xB7 Enter sends");
        s_hovered = ImGui::IsWindowHovered();
        if (clicked >= 0) {
            s_pick = (u32)clicked;
            slash_accept(n, false);
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
}

void chat_selector_set(ChatSelector* s, const char* const* labels, u32 count, u32 selected) {
    if (count > CHAT_SEL_ITEMS) count = CHAT_SEL_ITEMS;
    for (u32 i = 0; i < count; ++i) {
        str_copy(s->labels[i], CHAT_SEL_LABEL, labels[i] ? labels[i] : "");
        s->enabled[i] = true;
        s->tips[i] = nullptr;
    }
    s->count = count;
    s->selected = selected < count ? selected : 0;
}

void chat_set_input(const char* text) {
    ensure_input();
    const u32 n = text ? (u32)strlen(text) : 0;
    if (!vec_reserve(&s_input, n + 1)) return;
    if (n) memcpy(s_input.data, text, n);
    s_input.data[n] = 0;
    s_input.count = n + 1;
    ImGui::ClearActiveID();     // an active InputText keeps its own copy of the text
    s_refocus = true;
    s_cursor_end = true;
}

void chat_composer_focus() { s_refocus = true; }

bool chat_input_blank() {
    for (const char* p = s_input.data; p && *p; ++p)
        if (*p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') return false;
    return true;
}

// An active InputText keeps its own copy of the text: drop it so the next frame shows the buffer.
static void input_release() {
    if (s_input_id && ImGui::GetActiveID() == s_input_id) ImGui::ClearActiveID();
}

void chat_input_clear() {
    ensure_input();
    if (!s_input.data) return;
    s_input.data[0] = 0;
    s_input.count = 1;
    input_release();
}

void chat_input_swap(Vec<char>* other) {
    ensure_input();
    const Vec<char> t = s_input;
    s_input = *other;
    *other = t;
    ensure_input();         // `other` was never used
    input_release();
}

static bool has_content() { return !chat_input_blank() || chat_att_count(); }

static void send() {
    if (!has_content()) return;
    ChatState* st = chat_state();
    if (st->send_fn) {
        if (st->send_fn(st->send_user, s_input.data, chat_att_list(), chat_att_count())) chat_att_forget();
    } else {
        demo_send(s_input.data);
    }
    s_input.data[0] = 0;
    s_input.count = 1;
    st->scroll_bottom = true;
}

// ---- attachment chips ------------------------------------------------------------------------------------

static const char* att_icon(const AttachFile* a) {
    switch (a->kind) {
        case ATTK_IMAGE: return ICON_IMAGE;
        case ATTK_PDF:
        case ATTK_TEXT: return ICON_DOCUMENT;
        default: return !strcmp(a->mime, ATTACH_MIME_FOLDER) ? ICON_FOLDER : ICON_ATTACH;
    }
}

static void att_detail(const AttachFile* a, char* out, u32 cap) {
    if (a->kind == ATTK_TEXT) snprintf(out, cap, "%u line%s", a->lines, a->lines == 1 ? "" : "s");
    else if (a->kind == ATTK_REF && !strcmp(a->mime, ATTACH_MIME_FOLDER)) snprintf(out, cap, "folder");
    else if (a->bytes < 1024) snprintf(out, cap, "%llu B", (unsigned long long)a->bytes);
    else if (a->bytes < 1024 * 1024) snprintf(out, cap, "%llu KB", (unsigned long long)((a->bytes + 1023) / 1024));
    else snprintf(out, cap, "%.1f MB", a->bytes / (1024.0 * 1024.0));
}

// Appends text to the input (a blank line between) and focuses it.
static void input_append(const char* text, u32 len) {
    ensure_input();
    const u32 have = s_input.count ? s_input.count - 1 : 0;
    const u32 sep = have ? 2 : 0;
    if (!vec_reserve(&s_input, have + sep + len + 1)) return;
    if (sep) memcpy(s_input.data + have, "\n\n", 2);
    memcpy(s_input.data + have + sep, text, len);
    s_input.count = have + sep + len + 1;
    s_input.data[s_input.count - 1] = 0;
    ImGui::ClearActiveID();     // an active InputText keeps its own copy of the text
    s_refocus = true;
}

static f32 chip_height() { return px(ImGui::GetFrameHeight()); }
static f32 chip_gap() { return px(ImGui::GetStyle().ItemSpacing.x * 0.5f); }

static bool att_has_preview(const AttachFile* a) { return a->kind == ATTK_IMAGE && a->data.data && a->data.data[0]; }
// The leading thumbnail of an image chip (square box, a little inside the chip).
static f32 chip_thumb() { return px(chip_height() - 2.0f * px(ImGui::GetFontSize() * 0.15f)); }

// Hover preview of an image attachment: the image, its name / path under it.
static void image_preview_tooltip(const AttachFile* a) {
    const f32 fs = ImGui::GetFontSize();
    const ImageTex t = image_tex(a->data.data, fs * 24.0f);
    const ImVec2 sz = t.w ? image_fit(t.w, t.h, fs * 24.0f, fs * 18.0f) : ImVec2(fs * 8.0f, fs * 6.0f);
    ui_begin_tooltip();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    image_draw(ImGui::GetWindowDrawList(), t, p, ImVec2(p.x + sz.x, p.y + sz.y), px(fs * 0.2f));
    ImGui::Dummy(sz);
    if (t.w) ImGui::TextDisabled("%u \xC3\x97 %u", t.w, t.h);
    ImGui::PushTextWrapPos(p.x + (sz.x > fs * 16.0f ? sz.x : fs * 16.0f) - ImGui::GetWindowPos().x);
    ImGui::TextUnformatted(a->path[0] ? a->path : a->name);
    ImGui::PopTextWrapPos();
    ui_end_tooltip();
}

static f32 chip_width(const AttachFile* a, f32 max_w) {
    char detail[32];
    att_detail(a, detail, sizeof(detail));
    const f32 fs = ImGui::GetFontSize();
    const f32 lead = att_has_preview(a) ? chip_thumb() - fs * 0.3f : ImGui::CalcTextSize(att_icon(a)).x;
    const f32 w = lead + ImGui::CalcTextSize(a->name).x + ImGui::CalcTextSize(detail).x + fs * 2.6f + chip_height();
    return px(w < max_w ? w : max_w);
}

// Lays out (draw == false: only measures) the chips flowing from origin within width; returns their height.
static f32 chips(ImVec2 origin, f32 width, bool draw) {
    const u32 n = chat_att_count();
    if (!n) return 0.0f;
    AttachFile* atts = chat_att_list();
    const f32 h = chip_height(), gap = chip_gap(), fs = ImGui::GetFontSize();
    const f32 max_w = width < fs * 20.0f ? width : fs * 20.0f;
    f32 x = 0.0f, y = 0.0f;
    u32 remove = ~0u, menu = ~0u;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (u32 i = 0; i < n; ++i) {
        const AttachFile* a = &atts[i];
        const f32 w = chip_width(a, max_w);
        if (x > 0.0f && x + w > width) {
            x = 0.0f;
            y += h + gap;
        }
        if (draw) {
            const ImVec2 c0(origin.x + x, origin.y + y), c1(c0.x + w, c0.y + h);
            ImGui::PushID((int)i);
            ImGui::SetCursorScreenPos(c0);
            ImGui::InvisibleButton("##chip", ImVec2(w - h, h));
            const bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) menu = i;
            if (att_has_preview(a) && ImGui::IsItemClicked(ImGuiMouseButton_Left)) image_viewer_open(a->data.data, a->name);
            if (hov && att_has_preview(a)) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (hov && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                if (att_has_preview(a)) image_preview_tooltip(a);
                else if (a->kind == ATTK_TEXT) chat_text_preview_tooltip(a->data.data);
                else if (a->kind == ATTK_REF) ui_tooltip("%s", a->data.data ? a->data.data : "");
                else ui_tooltip("%s", a->path[0] ? a->path : a->name);
            }
            ImGui::SetCursorScreenPos(ImVec2(c1.x - h, c0.y));
            if (ui_icon_button("##remove", ICON_CLOSE, "Remove", h)) remove = i;
            ImGui::PopID();
            dl->AddRect(c0, c1, col32(hov ? g_pal.outline : g_pal.outline_variant), px(fs * 0.15f));
            const f32 ty = c0.y + px((h - fs) * 0.5f);
            dl->PushClipRect(c0, ImVec2(c1.x - h, c1.y), true);
            f32 tx = c0.x + px(fs * 0.6f);
            if (att_has_preview(a)) {
                const f32 box = chip_thumb(), inset = px((h - box) * 0.5f);
                const ImageTex t = image_tex(a->data.data, box);
                const ImVec2 sz = t.w ? image_fit(t.w, t.h, box, box) : ImVec2(box, box);
                const ImVec2 t0(c0.x + inset + px((box - sz.x) * 0.5f), c0.y + inset + px((box - sz.y) * 0.5f));
                image_draw(dl, t, t0, ImVec2(t0.x + sz.x, t0.y + sz.y), px(fs * 0.25f));
                tx = c0.x + inset + box + px(fs * 0.5f);
            } else {
                ui_icon(dl, ImVec2(tx + fs * 0.5f, c0.y + h * 0.5f), att_icon(a), fs, col32(g_pal.on_surface_variant));
                tx += fs * 1.5f;
            }
            dl->AddText(ImVec2(tx, ty), col32(g_pal.on_surface), a->name);
            tx += ImGui::CalcTextSize(a->name).x + fs * 0.5f;
            char detail[32];
            att_detail(a, detail, sizeof(detail));
            dl->AddText(ImVec2(tx, ty), col32(g_pal.on_surface_variant, 0.8f), detail);
            dl->PopClipRect();
        }
        x += w + gap;
    }
    if (draw) {
        static u32 s_menu_att = ~0u;
        if (menu != ~0u) {
            s_menu_att = menu;
            ImGui::OpenPopup("##att_menu");
        }
        if (ImGui::BeginPopup("##att_menu")) {
            const AttachFile* a = s_menu_att < chat_att_count() ? &atts[s_menu_att] : nullptr;
            if (a && a->kind == ATTK_TEXT && ui_selectable("Insert as text")) {
                input_append(a->data.data ? a->data.data : "", a->data.count);
                remove = s_menu_att;
            }
            if (a && ui_selectable("Remove")) remove = s_menu_att;
            if (!a) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (remove != ~0u) chat_att_remove(remove);
    }
    return px(y + h);
}

static void stop() {
    ChatState* st = chat_state();
    if (st->stop_fn) st->stop_fn(st->stop_user);
    else if (!st->transcript) demo_stop();
}

static f32 row_height() { return px(ImGui::GetFrameHeight()); }

// The box is laid out in whole pixels: ImGui truncates the input's child window size, so a fractional input height
// left its content a pixel taller than the window and the text scrolled (jittered) by that pixel.
static f32 inset() { return px(chat_metrics().pad * 0.6f); }
static f32 spacing() { return px(ImGui::GetStyle().ItemSpacing.y); }

// Everything in the box but the input: insets above and below, the selector row, the chips (att_h, 0 if none).
static f32 chrome_height(f32 att_h) { return 2 * inset() + row_height() + spacing() + (att_h > 0.0f ? att_h + spacing() : 0.0f); }

static f32 input_frame_w(f32 width) { return floorf(width - 2 * chat_metrics().pad + 2 * ImGui::GetStyle().FramePadding.x); }

// Lines the multiline input lays the text out in: InputTextLineIndexBuild's word wrap, at its wrap width (the frame
// less the left padding; the style has no scrollbar gutter).
static u32 input_lines(const char* text, f32 frame_w) {
    const f32 wrap_w = frame_w - ImGui::GetStyle().FramePadding.x;
    const char* end = text + strlen(text);
    u32 n = 0;
    for (const char* s = text; s < end; s = *s == '\n' ? s + 1 : s) {
        ++n;
        s = ImFontCalcWordWrapPositionEx(ImGui::GetFont(), ImGui::GetFontSize(), s, end, wrap_w > 1.0f ? wrap_w : 1.0f, ImDrawTextFlags_WrapKeepBlanks);
    }
    if (!n) n = 1;
    if (end > text && end[-1] == '\n') ++n;
    return n;
}

f32 chat_composer_height(f32 width, f32 max_h) {
    ensure_input();
    const ImGuiStyle& s = ImGui::GetStyle();
    const char* text = s_input.data ? s_input.data : "";
    // One line until the text wraps or gets a newline, then it grows.
    const f32 min_h = ceilf(ImGui::GetFontSize() + 2 * s.FramePadding.y);
    f32 input_h = ceilf((f32)input_lines(text, input_frame_w(width)) * ImGui::GetFontSize() + 2 * s.FramePadding.y);
    const f32 chrome = chrome_height(chips(ImVec2(0, 0), width - 2 * chat_metrics().pad, false));
    if (input_h + chrome > max_h) input_h = floorf(max_h - chrome);
    if (input_h < min_h) input_h = min_h;
    return input_h + chrome;
}

static bool shown(const ChatSelector* sel) { return !sel->hidden && sel->count; }

// Text of the closed chip: the owner's preview, else the selected item's label.
static const char* chip_text(const ChatSelector* sel) {
    return sel->preview[0] ? sel->preview : sel->labels[sel->selected < sel->count ? sel->selected : 0];
}

// Fill ring: a track circle and an arc closing clockwise from the top (warn at 80 %, error at 95 %). `size` is the
// row height it sits in.
static f32 ring_radius(f32 size) { return px(size * 0.27f); }
static f32 ring_thick(f32 size) { return px(size * 0.085f > 1.5f ? size * 0.085f : 1.5f); }
// Width the ring covers: the stroke straddles the radius, so half of it sticks out on each side.
static f32 ring_extent(f32 size) { return ceilf(ring_radius(size) * 2.0f + ring_thick(size)); }
static void fill_ring(ImDrawList* dl, ImVec2 c, f32 size, f32 fill) {
    const f32 r = ring_radius(size);
    const f32 thick = ring_thick(size);
    dl->AddCircle(c, r, col32(theme_mix(g_pal.outline_variant, g_pal.on_surface, 0.12f)), 32, thick);
    if (fill <= 0.0f) return;
    if (fill > 1.0f) fill = 1.0f;
    const ImVec4 col = fill >= 0.95f ? ui_col_error() : fill >= 0.8f ? ui_col_warn() : g_pal.primary;
    const f32 a0 = -IM_PI * 0.5f;
    dl->PathArcTo(c, r, a0, a0 + fill * 2.0f * IM_PI, 2 + (int)(fill * 32.0f));
    dl->PathStroke(col32(col), thick);
}

// The chip's rings ("  5h ◔  week ◔"): width, and drawing into the chip's slot.
static f32 chip_rings_width(const ChatSelector* sel) {
    const f32 fs = ImGui::GetFontSize(), h = ImGui::GetFrameHeight();
    f32 w = 0.0f;
    for (u32 i = 0; i < sel->ring_count; ++i) w += fs * 0.5f + ImGui::CalcTextSize(sel->rings[i].tag).x + fs * 0.25f + ring_extent(h);
    return ceilf(w);
}
static void chip_rings_draw(const ChatSelector* sel, const UiChipSlot& slot) {
    if (slot.max.x <= slot.min.x) return;
    const f32 fs = ImGui::GetFontSize(), h = ImGui::GetFrameHeight();
    const f32 ext = ring_extent(h), ty = floorf(slot.min.y + ImGui::GetStyle().FramePadding.y), cy = (slot.min.y + slot.max.y) * 0.5f;
    slot.dl->PushClipRect(slot.min, slot.max, true);
    f32 x = slot.min.x;
    for (u32 i = 0; i < sel->ring_count; ++i) {
        x += fs * 0.5f;
        slot.dl->AddText(ImVec2(x, ty), slot.ink, sel->rings[i].tag);
        x += ImGui::CalcTextSize(sel->rings[i].tag).x + fs * 0.25f;
        fill_ring(slot.dl, ImVec2(x + ext * 0.5f, cy), h, sel->rings[i].pct / 100.0f);
        x += ext;
    }
    slot.dl->PopClipRect();
}

// Natural width of a selector chip (label + rings + chevron), as ui_begin_chip_combo sizes it.
static f32 selector_width(const ChatSelector* sel) {
    const ImGuiStyle& s = ImGui::GetStyle();
    return floorf(ImGui::CalcTextSize(chip_text(sel)).x + chip_rings_width(sel) + s.FramePadding.x * 2 + floorf(ImGui::GetFontSize() * 0.7f) +
                  s.ItemInnerSpacing.x);
}

// Context fill of the session: "ctx ◔", laid out like a chip's rings; hover for the usage details.
static const char* const CTX_TAG = "ctx";
static f32 context_ring_width(f32 size) {
    const f32 fs = ImGui::GetFontSize();
    return floorf(ImGui::GetStyle().FramePadding.x + ImGui::CalcTextSize(CTX_TAG).x + fs * 0.25f + ring_extent(size) + fs * 0.3f);
}
static void context_ring(ImDrawList* dl, f32 fill, f32 w, f32 size) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##ctx", ImVec2(w, size));
    const bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) chat_usage_tooltip();
    const f32 fs = ImGui::GetFontSize();
    f32 x = p.x + ImGui::GetStyle().FramePadding.x;
    dl->AddText(ImVec2(x, floorf(p.y + ImGui::GetStyle().FramePadding.y)), col32(hov ? g_pal.on_surface : g_pal.on_surface_variant), CTX_TAG);
    x += ImGui::CalcTextSize(CTX_TAG).x + fs * 0.25f;
    fill_ring(dl, ImVec2(x + ring_extent(size) * 0.5f, p.y + size * 0.5f), size, fill);
}

// Returns whether its popup is open.
static bool selector(u32 k, ChatSelector* sel) {
    if (!shown(sel)) return false;
    if (sel->selected >= sel->count) sel->selected = 0;
    ImGui::PushID((int)k);
    // Items with a usage hint: the popup is wide enough for label + hint side by side (the chip combo's popup
    // honors a size constraint set before it).
    f32 need = 0.0f;
    const f32 hint_gap = ImGui::GetFontSize() * 1.5f;
    for (u32 i = 0; i < sel->count; ++i)
        if (sel->hints[i][0]) {
            const f32 w = ImGui::CalcTextSize(sel->labels[i]).x + hint_gap + ImGui::CalcTextSize(sel->hints[i]).x + ImGui::GetStyle().WindowPadding.x * 2;
            if (w > need) need = w;
        }
    if (need > 0.0f) ImGui::SetNextWindowSizeConstraints(ImVec2(need, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
    UiChipSlot slot;
    const bool open = ui_begin_chip_combo("##sel", chip_text(sel), 0.0f, chip_rings_width(sel), &slot);
    chip_rings_draw(sel, slot);
    if (!open && sel->tooltip[0]) theme_help(sel->tooltip);
    if (open) {
        for (u32 i = 0; i < sel->count; ++i) {
            ImGui::PushID((int)i);
            if (ui_selectable(sel->labels[i], i == sel->selected, sel->enabled[i] ? 0 : ImGuiSelectableFlags_Disabled) && i != sel->selected) {
                sel->selected = i;
                sel->changed = true;
            }
            if (sel->hints[i][0]) {
                const ImVec2 r0 = ImGui::GetItemRectMin(), r1 = ImGui::GetItemRectMax();
                const f32 hw = ImGui::CalcTextSize(sel->hints[i]).x;
                ImGui::GetWindowDrawList()->AddText(ImVec2(r1.x - hw, r0.y + (r1.y - r0.y - ImGui::GetFontSize()) * 0.5f),
                                                    col32(g_pal.on_surface_variant, 0.85f), sel->hints[i]);
            }
            if (sel->tips[i]) theme_help(sel->tips[i]);
            if (i == sel->selected) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    ImGui::SameLine(0, px(ImGui::GetStyle().ItemSpacing.x * 0.25f));
    return open;
}

// Scroll offset of the selector strip when it is `over` px wider than its room: hold, glide to the end, hold, glide
// back. The clock stops while `frozen` (hovered, a popup open) so a chip stays put to be clicked.
static f32 marquee_offset(f32 over, bool frozen) {
    static f64 s_clock, s_last;
    const f64 now = timer_now();
    const f64 dt = now - s_last;
    s_last = now;
    if (over <= 0.0f) {
        s_clock = 0.0;
        return 0.0f;
    }
    if (!frozen && dt > 0.0 && dt < 0.25) s_clock += dt;    // a long gap (idle, hidden) resumes where it was
    const f64 hold = 1.5, speed = 40.0 * theme_scale(), glide = over / speed;
    f64 t = fmod(s_clock, 2.0 * (hold + glide));
    if (!frozen) app_wake_in(t < hold || (t >= hold + glide && t < 2.0 * hold + glide) ? 0.1 : 1.0 / 60.0);
    if (t < hold) return 0.0f;
    t -= hold;
    if (t < glide) return (f32)(t * speed);
    t -= glide;
    if (t < hold) return over;
    t -= hold;
    return over - (f32)(t * speed);
}

// Fade at a cut edge of the strip, into the box color `bg` (dir +1: fades in from the left edge, -1: from the right).
static void edge_fade(ImDrawList* dl, f32 x, f32 y0, f32 y1, f32 w, int dir, const ImVec4& bg) {
    const ImU32 solid = col32(bg), clear = col32(bg, 0.0f);
    if (dir > 0) dl->AddRectFilledMultiColor(ImVec2(x, y0), ImVec2(x + w, y1), solid, clear, clear, solid);
    else dl->AddRectFilledMultiColor(ImVec2(x - w, y0), ImVec2(x, y1), clear, solid, solid, clear);
}

void chat_composer_draw(f32 width, f32 height) {
    ensure_input();
    if (!s_input.data) return;
    ChatState* st = chat_state();
    const ChatMetrics cm = chat_metrics();
    const ImGuiStyle& s = ImGui::GetStyle();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 round = px(cm.size * 0.5f);
    const bool active_box = ImGui::GetActiveID() == ImGui::GetID("##composer");
    dl->AddRectFilled(p0, ImVec2(p0.x + width, p0.y + height), col32(theme_is_dark() ? g_pal.container_high : g_pal.surface), round);
    dl->AddRect(p0, ImVec2(p0.x + width, p0.y + height), col32(active_box ? theme_mix(g_pal.outline_variant, g_pal.primary, 0.7f) : theme_mix(g_pal.outline_variant, g_pal.outline, 0.25f)),
                round, active_box ? 1.5f : 1.0f);

    // Attachment chips, then the input.
    f32 att_h = chips(ImVec2(0, 0), width - 2 * cm.pad, false);
    const f32 input_h = height - chrome_height(att_h);
    if (att_h > 0.0f) {
        chips(ImVec2(p0.x + cm.pad * 0.6f, p0.y + inset()), width - 2 * cm.pad, true);
        att_h += spacing();
    }
    const ImVec2 ip(floorf(p0.x + cm.pad - s.FramePadding.x), floorf(p0.y) + inset() + att_h);
    ImGui::SetCursorScreenPos(ip);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    if (s_refocus) {
        ImGui::SetKeyboardFocusHere();
        s_refocus = false;
    }
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_CtrlEnterForNewLine | ImGuiInputTextFlags_EnterReturnsTrue |
                                      ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_WordWrap |
                                      ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackAlways;
    ImGui::BeginDisabled(st->model.input_disabled);
    slash_keys();
    const bool entered = ImGui::InputTextMultiline("##composer", s_input.data, s_input.cap, ImVec2(input_frame_w(width), input_h),
                                                   flags, resize_cb);
    s_input_id = ImGui::GetItemID();
    if (ImGui::IsItemEdited())          // typing keeps the chat's agent up (sess_release_agent)
        if (AgentSession* cur = chat_session_current()) sess_touch(cur);
    chat_att_paste_target(s_input_id);
    ImGui::EndDisabled();
    const bool active = ImGui::IsItemActive();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    if (!s_input.data[0] && !active) {
        const char* hint = st->model.placeholder[0] ? st->model.placeholder : "Ask anything, / for commands";
        dl->AddText(ImVec2(ip.x + s.FramePadding.x, ip.y + s.FramePadding.y), col32(g_pal.on_surface_variant, 0.8f), hint);
    }
    if (entered && !slash_accept(slash_items(s_input.data), true)) {
        if (!chat_running() || st->send_fn) send();     // a session queues messages sent while a turn runs
        s_refocus = true;
    }
    slash_popup(ImVec2(p0.x + cm.pad * 0.5f, p0.y - px(s.ItemSpacing.y)), active);

    // Selectors + Send / Stop.
    const f32 ry = px(p0.y + height - inset() - row_height());
    const bool running = chat_running();
    const f32 bw = row_height();
    const f32 gap = px(s.ItemSpacing.x * 0.5f);
    const ImVec2 bp(px(p0.x + width - cm.pad * 0.6f - bw), ry);
    ImGui::SetCursorScreenPos(ImVec2(p0.x + cm.pad * 0.5f, ry));
    if (ui_icon_button("##attach", ICON_ATTACH, "Attach files (or paste / drop them here)", bw, false, !st->model.input_disabled)) chat_att_pick();
    ImGui::SameLine(0, gap);
    // Selectors + context ring at their natural widths in a clipped strip between attach and send; when they don't
    // fit, the strip scrolls end to end (marquee), held still while hovered or while one of its popups is open.
    static bool s_strip_popup;              // a selector's popup was open last frame
    const f32 sel_gap = px(s.ItemSpacing.x * 0.25f);
    const f32 ctx_fill = chat_context_fill();
    const f32 ring_slot = context_ring_width(bw);
    f32 content = ctx_fill >= 0.0f ? ring_slot + sel_gap : 0.0f;
    for (u32 k = 0; k < CHAT_SEL_COUNT; ++k)
        if (shown(&st->model.sel[k])) content += selector_width(&st->model.sel[k]) + sel_gap;
    const ImVec2 strip0(ImGui::GetCursorScreenPos().x, ry), strip1(bp.x - gap, ry + bw);
    const f32 over = content - sel_gap - (strip1.x - strip0.x);
    const bool strip_hov = ImGui::IsMouseHoveringRect(strip0, strip1) && ImGui::IsWindowHovered();
    const f32 off = px(marquee_offset(over, strip_hov || s_strip_popup));
    ImGui::PushClipRect(strip0, strip1, true);
    ImGui::SetCursorScreenPos(ImVec2(strip0.x - off, ry));
    s_strip_popup = false;
    for (u32 k = 0; k < CHAT_SEL_COUNT; ++k)
        if (selector(k, &st->model.sel[k])) s_strip_popup = true;
    if (ctx_fill >= 0.0f) context_ring(dl, ctx_fill, ring_slot, bw);
    if (over > 0.0f) {
        const ImVec4 box_bg = theme_is_dark() ? g_pal.container_high : g_pal.surface;
        const f32 fade = px(ImGui::GetFontSize() * 1.2f);
        if (off > 0.5f) edge_fade(dl, strip0.x, strip0.y, strip1.y, fade, +1, box_bg);
        if (off < over - 0.5f) edge_fade(dl, strip1.x, strip0.y, strip1.y, fade, -1, box_bg);
    }
    ImGui::PopClipRect();
    // Round send / stop button: primary when there is something to send, tonal while a turn runs.
    const bool can_send = running || has_content();
    ImGui::SetCursorScreenPos(bp);
    ImGui::BeginDisabled(!can_send);
    const bool clicked = ImGui::InvisibleButton("##send", ImVec2(bw, bw));
    const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImGui::EndDisabled();
    if (can_send) ui_item_tooltip(running ? "Stop" : "Send (Enter)");
    const ImVec2 bc(bp.x + bw * 0.5f, bp.y + bw * 0.5f);
    ImVec4 fill = running ? theme_mix(g_pal.container, g_pal.on_surface, 0.12f) : can_send ? g_pal.primary : theme_mix(g_pal.container, g_pal.on_surface, 0.08f);
    if (can_send && (hov || held)) fill = theme_mix(fill, running ? g_pal.on_surface : g_pal.on_primary, held ? 0.18f : 0.10f);
    dl->AddCircleFilled(bc, bw * 0.5f, col32(fill), 32);
    const ImU32 ink = running ? col32(g_pal.on_surface) : can_send ? col32(g_pal.on_primary) : col32(g_pal.on_surface_variant, 0.6f);
    if (running) {
        const f32 inset = px(bw * 0.30f);
        dl->AddRectFilled(ImVec2(bp.x + inset, bp.y + inset), ImVec2(bp.x + bw - inset, bp.y + bw - inset), ink,
                          px((bw - inset * 2.0f) * 0.10f));
    } else {
        ui_icon(dl, bc, ICON_SEND, px(cm.size * 0.95f), ink);
    }
    if (clicked && can_send) {
        if (running) stop();
        else send();
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + height));
    ImGui::Dummy(ImVec2(width, 0));
}
