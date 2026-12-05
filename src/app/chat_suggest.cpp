// Suggested replies above the composer (app/chat_internal.h, text/suggest.h): the buttons from the trailing
// <suggested-replies> block of the agent's last message, shown once its turn has ended. A click sends the reply,
// a right click puts it into the composer to edit first.
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "text/suggest.h"
#include <string.h>

namespace {
struct SuggestView {
    Suggestions s;
    u64 key;            // the text part the replies came from
};
}  // namespace

static u64 s_used;      // the part whose reply was sent: hidden until the transcript moves on

// ADE_DEMO_SUGGEST: made-up replies when no session is open (screenshots).
static const char* const DEMO_ITEMS[] = { "Merge into dev", "Commit to a new branch", "Fix it here", "Show me the diff first" };

static bool suggest_view(SuggestView* v) {
    v->s.count = 0;
    v->key = 0;
    if (!chat_session_current()) {
        if (!demo_env("ADE_DEMO_SUGGEST")) return false;
        for (const char* d : DEMO_ITEMS) str_copy(v->s.items[v->s.count++], SUGGEST_LEN, d);
        return true;
    }
    if (chat_running() || chat_composer_blocked()) return false;
    const Transcript* t = chat_transcript();
    if (!t || !t->msgs.count) return false;
    const u32 m = t->msgs.count - 1;
    const Msg* msg = &t->msgs.data[m];
    if (msg->role != ROLE_ASSISTANT || msg->stop >= STOP_MAX_TOKENS) return false;
    for (u32 i = msg->part_count; i-- > 0;) {
        const Part* p = tr_part(t, m, i);
        if (p->kind != PART_TEXT || !p->text) continue;
        const char* s = tr_s(t, p->text);
        v->key = ((u64)chat_state()->gen << 32) ^ (u64)(msg->first_part + i + 1) ^ (u64)(uintptr_t)t;
        return v->key != s_used && suggest_parse(s, (u32)strlen(s), &v->s);
    }
    return false;
}

static f32 chip_h() { return px(ImGui::GetFrameHeight()); }
static f32 chip_gap() { return px(ImGui::GetStyle().ItemSpacing.x * 0.6f); }

static f32 chip_w(const char* text, f32 max_w) {
    const ChatMetrics cm = chat_metrics();
    const f32 w = text_width(g_fonts.regular, cm.small, text, text + strlen(text)) + px(cm.small * 1.8f);
    return px(w < max_w ? w : max_w);
}

// Lays out the chips right-aligned in rows (the user's side), from the bottom row up so the last ones sit nearest
// the composer. draw == false: only measures. Returns the height.
static f32 chips(const SuggestView* v, ImVec2 origin, f32 width, bool draw) {
    const ChatMetrics cm = chat_metrics();
    const f32 h = chip_h(), gap = chip_gap();
    // Rows: greedy, in order.
    u32 row_of[SUGGEST_MAX];
    f32 row_w[SUGGEST_MAX] = {};
    u32 rows = 0;
    for (u32 i = 0; i < v->s.count; ++i) {
        const f32 w = chip_w(v->s.items[i], width);
        if (!rows || row_w[rows - 1] + gap + w > width) row_w[rows++] = w;
        else row_w[rows - 1] += gap + w;
        row_of[i] = rows - 1;
    }
    const f32 total = rows ? rows * h + (rows - 1) * gap : 0.0f;
    if (!draw) return total;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    i32 send = -1, edit = -1;
    f32 x = 0.0f;
    u32 row = ~0u;
    for (u32 i = 0; i < v->s.count; ++i) {
        const char* text = v->s.items[i];
        if (row_of[i] != row) {
            row = row_of[i];
            x = origin.x + width - row_w[row];
        }
        const f32 w = chip_w(text, width);
        const ImVec2 c0(px(x), origin.y + row * (h + gap)), c1(c0.x + w, c0.y + h);
        x += w + gap;
        ImGui::PushID((int)i);
        ImGui::SetCursorScreenPos(c0);
        const bool clicked = ImGui::InvisibleButton("##reply", ImVec2(w, h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
        const bool hov = ImGui::IsItemHovered();
        if (clicked) (ImGui::IsMouseReleased(ImGuiMouseButton_Right) ? edit : send) = (i32)i;
        ImGui::PopID();
        if (hov) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ui_hot_rect(dl, c0, c1);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) ui_tooltip("%s\nClick to send \xC2\xB7 right click to edit first", text);
        }
        dl->AddRect(c0, c1, col32(hov ? g_pal.outline : g_pal.outline_variant), ImGui::GetStyle().FrameRounding);
        const f32 pad = px(cm.small * 0.9f);
        dl->PushClipRect(ImVec2(c0.x + pad * 0.5f, c0.y), ImVec2(c1.x - pad * 0.5f, c1.y), true);
        dl->AddText(g_fonts.regular, cm.small, ImVec2(c0.x + pad, c0.y + px((h - cm.small) * 0.5f)), col32(g_pal.on_surface), text);
        dl->PopClipRect();
    }
    if (send >= 0) {
        ChatState* st = chat_state();
        s_used = v->key;
        if (st->send_fn) st->send_fn(st->send_user, v->s.items[send], nullptr, 0);
        st->scroll_bottom = true;
    } else if (edit >= 0) {
        chat_set_input(v->s.items[edit]);
    }
    return total;
}

f32 chat_suggest_height(f32 width) {
    SuggestView v;
    if (!suggest_view(&v)) return 0.0f;
    return chips(&v, ImVec2(0, 0), width, false);
}

void chat_suggest_draw(f32 width, f32 height) {
    SuggestView v;
    if (!suggest_view(&v)) return;
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    chips(&v, p0, width, true);
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + height + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
}
