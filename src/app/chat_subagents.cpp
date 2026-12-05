// Subagents in the Chat panel (app/chat_internal.h, app/subagents.h): the "N subagents working" bar above the
// status line (click unfolds the list; a row opens that subagent), and the subagent view's bar above its transcript
// and note in place of the composer.
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "zc/str.h"
#include <stdio.h>
#include <string.h>

constexpr u32 SUB_ROWS_VISIBLE = 6;         // more rows scroll inside the bar

namespace {
struct SubsFrame {
    i32 open_index;         // the shown chat in g_sessions.open (-1 = none)
    SubItem items[SUBS_MAX];
    u32 count, running;
};
}  // namespace

static SubsFrame s_frame;
static bool s_unfolded;
static i32 s_pending_open_idx = -1;
static SubItem s_pending_open_item;

static i32 current_index() {
    AgentSession* s = chat_session_current();
    for (u32 i = 0; s && i < g_sessions.count; ++i)
        if (g_sessions.open[i].s == s) return (i32)i;
    return -1;
}

static void load_frame() {
    s_frame.open_index = current_index();
    s_frame.count = s_frame.running = 0;
    if (s_frame.open_index >= 0) s_frame.count = subs_list((u32)s_frame.open_index, true, s_frame.items, SUBS_MAX, &s_frame.running);
}

static f32 row_h() { return px(ImGui::GetFrameHeight()); }

// Status dot of a subagent: running / waiting / failed as the session badges, a check when it finished.
static void item_dot(ImDrawList* dl, ImVec2 c, f32 r, const SubItem* it) {
    if (it->badge != BADGE_NONE) sessui_draw_dot(dl, c, r, it->badge);
    else ui_icon(dl, c, ICON_CHECK, r * 3.0f, col32(g_pal.on_surface_variant));
}

// One subagent row: dot, title, status; true when clicked.
static bool item_row(ImDrawList* dl, const SubItem* it, u32 i, ImVec2 a, f32 w, bool selected) {
    const ChatMetrics cm = chat_metrics();
    const f32 h = row_h();
    ImGui::PushID((int)i);
    ImGui::SetCursorScreenPos(a);
    const bool click = ImGui::InvisibleButton("##sub", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    const ImVec2 b(a.x + w, a.y + h);
    if (selected) dl->AddRectFilled(a, b, col32(g_pal.primary_container), px(cm.size * 0.3f));
    else if (hov) ui_hot_rect(dl, a, b);
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const f32 cy = a.y + h * 0.5f;
    f32 x = a.x + px(cm.pad * 0.6f);
    item_dot(dl, ImVec2(x + px(cm.small * 0.3f), cy), px(cm.small * 0.26f), it);
    x += px(cm.small * 1.2f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    const f32 sw = text_width(g_fonts.regular, cm.small, it->status, nullptr);
    const f32 sx = b.x - sw - px(cm.pad * 0.6f), ty = a.y + px((h - cm.small) * 0.5f);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(sx, ty), it->failed ? col32(g_pal.error) : dim, it->status);
    const f32 title_right = sx - px(cm.pad * 0.5f);
    dl->PushClipRect(ImVec2(x, a.y), ImVec2(title_right, b.y), true);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(x, ty), col32(selected ? g_pal.on_primary_container : g_pal.on_surface), it->title);
    dl->PopClipRect();
    if (hov) {
        const char* hint = it->kind == SUBK_TASK ? "Show this subagent's conversation" : "Open this chat";
        if (text_width(g_fonts.regular, cm.small, it->title, nullptr) > title_right - x) ui_tooltip("%s \xE2\x80\x94 %s\n%s", it->title, it->status, hint);
        else ui_tooltip("%s", hint);
    }
    return click;
}

static bool is_viewed(const SubItem* it) {
    const SubagentView* v = chat_subview();
    const char* call = v ? subview_call(chat_session_current()) : nullptr;
    return call && it->kind == SUBK_TASK && !strcmp(call, it->call_id);
}

// ---- "N subagents working" -----------------------------------------------------------------------------

f32 chat_subs_height(f32) {
    load_frame();
    const bool shown = s_frame.running || (chat_subview() && s_frame.count);    // the view keeps it: hop between them
    if (!shown) {
        s_unfolded = false;
        return 0.0f;
    }
    const u32 rows = s_unfolded ? (s_frame.count < SUB_ROWS_VISIBLE ? s_frame.count : SUB_ROWS_VISIBLE) : 0;
    const ChatMetrics cm = chat_metrics();
    return px(row_h() + row_h() * (f32)rows + (rows ? cm.pad * 0.4f : 0.0f));
}

void chat_subs_draw(f32 w, f32 h) {
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 rh = row_h();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.container), px(cm.size * 0.35f));
    char head[96];
    const u32 done = s_frame.count - s_frame.running;
    if (s_frame.running) snprintf(head, sizeof(head), "%u subagent%s working", s_frame.running, s_frame.running == 1 ? "" : "s");
    else snprintf(head, sizeof(head), "Subagents");
    char tail[48] = "";
    if (done) snprintf(tail, sizeof(tail), "%u finished", done);
    ImGui::SetCursorScreenPos(p0);
    if (ImGui::InvisibleButton("##subs_head", ImVec2(w, rh))) s_unfolded = !s_unfolded;
    const bool hov = ImGui::IsItemHovered();
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_hot_rect(dl, p0, ImVec2(p0.x + w, p0.y + rh));
        ui_tooltip(s_unfolded ? "Hide the list" : "Show them: click one to see what it is doing");
    }
    const f32 cy = p0.y + rh * 0.5f;
    f32 x = p0.x + px(cm.pad * 0.6f);
    if (s_frame.running) sessui_draw_dot(dl, ImVec2(x + px(cm.small * 0.3f), cy), px(cm.small * 0.26f), BADGE_RUNNING);
    else ui_icon(dl, ImVec2(x + px(cm.small * 0.3f), cy), ICON_PEOPLE, px(cm.small * 0.9f), col32(g_pal.on_surface_variant));
    x += px(cm.small * 1.2f);
    const f32 ty = p0.y + px((rh - cm.small) * 0.5f);
    dl->AddText(g_fonts.bold, cm.small, ImVec2(x, ty), col32(g_pal.on_surface), head);
    if (tail[0]) {
        const f32 hw = text_width(g_fonts.bold, cm.small, head, nullptr);
        dl->AddText(g_fonts.regular, cm.small, ImVec2(x + hw + px(cm.small * 0.6f), ty), col32(g_pal.on_surface_variant), tail);
    }
    ui_icon(dl, ImVec2(p0.x + w - px(cm.pad * 0.6f + cm.small * 0.4f), cy), s_unfolded ? ICON_CHEVRON_DOWN : ICON_CHEVRON_UP,
            px(cm.small * 0.7f), col32(g_pal.on_surface_variant));
    i32 open = -1;
    if (s_unfolded && s_frame.count) {
        const f32 list_h = p0.y + h - px(cm.pad * 0.4f) - (p0.y + rh);
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + rh));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        const bool vis = ImGui::BeginChild("##subs_rows", ImVec2(w, list_h > 1 ? list_h : 1), ImGuiChildFlags_None);
        ImGui::PopStyleVar();
        if (vis) {
            ImDrawList* cdl = ImGui::GetWindowDrawList();
            const ImVec2 c0 = ImGui::GetCursorScreenPos();
            const f32 inset = px(cm.pad * 0.3f);
            for (u32 i = 0; i < s_frame.count; ++i) {
                const SubItem* it = &s_frame.items[i];
                if (item_row(cdl, it, i, ImVec2(c0.x + inset, c0.y + rh * (f32)i), w - inset * 2, is_viewed(it))) open = (i32)i;
            }
            ImGui::SetCursorScreenPos(ImVec2(c0.x, c0.y + rh * (f32)s_frame.count));
            ImGui::Dummy(ImVec2(0, 0));
        }
        ImGui::EndChild();
    }
    if (s_frame.running) app_wake_in(1.0);      // the elapsed times tick
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
    if (open >= 0 && s_frame.open_index >= 0) {
        s_pending_open_idx = s_frame.open_index;
        s_pending_open_item = s_frame.items[open];
    }
}

void chat_subs_flush() {
    if (s_pending_open_idx < 0) return;
    const i32 idx = s_pending_open_idx;
    const SubItem it = s_pending_open_item;
    s_pending_open_idx = -1;
    subs_open((u32)idx, &it);
}

// ---- subagent view -------------------------------------------------------------------------------------

static const SubItem* viewed_item() {
    for (u32 i = 0; i < s_frame.count; ++i)
        if (is_viewed(&s_frame.items[i])) return &s_frame.items[i];
    return nullptr;
}

f32 chat_subview_header_height() {
    if (!chat_subview()) return 0.0f;
    load_frame();       // chat_subs_height reloads it later in the frame; this is cheap (a few small copies)
    return px(row_h() * 1.3f);
}

void chat_subview_header_draw(f32 w, f32 h) {
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.container), px(cm.size * 0.35f));
    const f32 bs = row_h();
    ImGui::SetCursorScreenPos(ImVec2(p0.x + px(cm.pad * 0.3f), p0.y + px((h - bs) * 0.5f)));
    bool back = ui_icon_button("##sub_back", ICON_BACK, "Back to the chat (Esc)", bs);
    const SubItem* it = viewed_item();
    const f32 cy = p0.y + h * 0.5f;
    f32 x = p0.x + px(cm.pad * 0.3f) + bs + px(cm.pad * 0.4f);
    if (it) {
        item_dot(dl, ImVec2(x + px(cm.small * 0.3f), cy), px(cm.small * 0.28f), it);
        x += px(cm.small * 1.2f);
    }
    const char* label = "Subagent";
    const f32 lw = text_width(g_fonts.regular, cm.small, label, nullptr);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(x, p0.y + px((h - cm.small) * 0.5f)), col32(g_pal.on_surface_variant), label);
    x += lw + px(cm.small * 0.6f);
    f32 right = p0.x + w - px(cm.pad * 0.6f);
    if (it) {
        const f32 sw = text_width(g_fonts.regular, cm.small, it->status, nullptr);
        right -= sw;
        dl->AddText(g_fonts.regular, cm.small, ImVec2(right, p0.y + px((h - cm.small) * 0.5f)), it->failed ? col32(g_pal.error) : col32(g_pal.on_surface_variant),
                    it->status);
        right -= px(cm.pad * 0.6f);
        if (it->running) app_wake_in(1.0);
    }
    dl->PushClipRect(ImVec2(x, p0.y), ImVec2(right, p0.y + h), true);
    dl->AddText(g_fonts.bold, cm.size, ImVec2(x, p0.y + px((h - cm.size) * 0.5f)), col32(g_pal.on_surface), it ? it->title : "subagent");
    dl->PopClipRect();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
        back = true;
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
    if (back) subview_close();      // takes effect next frame (this one is drawn from the locked view)
}

f32 chat_subview_footer_height() {
    const ChatMetrics cm = chat_metrics();
    return px(row_h() + cm.pad);
}

void chat_subview_footer_draw(f32 w, f32 h) {
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.outline_variant), px(cm.size * 0.5f));
    const char* back_label = ICON_BACK "  Back to the chat";
    const ImVec2 bsz(px(ImGui::CalcTextSize(back_label).x + ImGui::GetStyle().FramePadding.x * 2), row_h());
    const f32 bx = p0.x + w - bsz.x - px(cm.pad * 0.5f);
    const SubagentView* v = chat_subview();
    const char* note = v && v->running ? "Read only: its final message goes back to the chat." : "Finished: its final message went back to the chat.";
    const f32 tx = p0.x + px(cm.pad);
    dl->PushClipRect(ImVec2(tx, p0.y), ImVec2(bx - px(cm.pad * 0.5f), p0.y + h), true);
    dl->AddText(g_fonts.regular, cm.small, ImVec2(tx, p0.y + px((h - cm.small) * 0.5f)), col32(g_pal.on_surface_variant), note);
    dl->PopClipRect();
    ImGui::SetCursorScreenPos(ImVec2(bx, p0.y + px((h - bsz.y) * 0.5f)));
    if (ui_button(back_label, UI_BTN_TEXT, bsz)) subview_close();
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h));
    ImGui::Dummy(ImVec2(0, 0));
}
