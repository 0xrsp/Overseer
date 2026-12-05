// Queued prompts above the composer (app/chat_internal.h): the messages waiting for the running turn, each with
// "Send now" (stops the turn, runs this one next) and "Remove".
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/session_ui.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include <stdio.h>
#include <string.h>

constexpr u32 QUEUE_ROWS_MAX = 5;       // more are summed up in a "+N more" line

namespace {
struct QueueView {
    QueuedMsg rows[QUEUE_ROWS_MAX];
    u32 shown, total;
    bool demo;
};
}  // namespace

// ADE_DEMO_QUEUE: made-up queued messages when no session is open (screenshots).
static const QueuedMsg DEMO_ROWS[] = {
    { 1, false, "Also add a test for the 429 path with a Retry-After header", 0 },
    { 2, false, "Then update docs/DESIGN.md \xE2\x80\x94 the retry section still says we give up after one try, "
                "which hasn't been true since the backoff landed", 2 },
    { 3, true, "", 0 },
};

static QueueView queue_view() {
    QueueView v = {};
    AgentSession* s = chat_session_current();
    if (!s) {
        v.demo = demo_env("ADE_DEMO_QUEUE");
        if (!v.demo) return v;
        v.total = v.shown = ARRAY_COUNT(DEMO_ROWS);
        for (u32 i = 0; i < v.shown; ++i) v.rows[i] = DEMO_ROWS[i];
        return v;
    }
    QueuedMsg m;
    while (sess_queued(s, v.total, &m)) {
        if (v.shown < QUEUE_ROWS_MAX) v.rows[v.shown++] = m;
        ++v.total;
    }
    return v;
}

static f32 row_h() { return px(ImGui::GetFrameHeight()); }

f32 chat_queue_height(f32) {
    const QueueView v = queue_view();
    if (!v.total) return 0.0f;
    const ChatMetrics cm = chat_metrics();
    const f32 more = v.total > v.shown ? cm.small_h : 0.0f;
    return px(row_h() * (f32)v.shown + more + cm.pad * 0.5f);
}

// One line of the message: its first line, "/compact" for a compaction, plus an attachment count.
static void row_label(const QueuedMsg* m, char* out, u32 cap) {
    out[0] = 0;
    if (m->compact) {
        snprintf(out, cap, "/compact%s%s", m->text[0] ? " " : "", m->text);
    } else {
        const char* t = m->text;
        while (*t == ' ' || *t == '\n' || *t == '\r' || *t == '\t') ++t;
        u32 n = 0;
        for (; t[n] && t[n] != '\n' && t[n] != '\r' && n + 1 < cap; ++n) out[n] = t[n] == '\t' ? ' ' : t[n];
        while (n > 0 && ((u8)t[n] & 0xC0) == 0x80) --n;     // cut mid-character: drop it whole
        out[n] = 0;
        if (t[n] == '\n' || t[n] == '\r') str_append(out, cap, " \xE2\x80\xA6");
    }
    if (m->att_count) {
        char att[48];
        snprintf(att, sizeof(att), "%s(+%u attachment%s)", out[0] ? "  " : "", m->att_count, m->att_count == 1 ? "" : "s");
        str_append(out, cap, att);
    }
}

void chat_queue_draw(f32 w, f32 h) {
    const QueueView v = queue_view();
    if (!v.total) return;
    const ChatMetrics cm = chat_metrics();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(g_pal.container), px(cm.size * 0.35f));
    const ImU32 dim = col32(g_pal.on_surface_variant), fg = col32(g_pal.on_surface);
    const f32 rh = row_h(), btn = rh;
    const f32 x = p0.x + cm.pad, right = p0.x + w - px(cm.pad * 0.5f);
    f32 y = p0.y + px(cm.pad * 0.25f);
    AgentSession* s = chat_session_current();
    for (u32 i = 0; i < v.shown; ++i, y += rh) {
        const QueuedMsg* m = &v.rows[i];
        ImGui::PushID((int)m->id);
        ui_icon(dl, ImVec2(x + px(cm.small * 0.45f), y + rh * 0.5f), ICON_HISTORY, px(cm.small * 0.8f), dim);
        // Buttons on the right: Send now, Remove.
        const f32 bx = right - btn * 2;
        ImGui::SetCursorScreenPos(ImVec2(bx, y));
        if (ui_icon_button("##now", ICON_SEND, "Send now: stops the current turn and runs this message next", btn) && s)
            sessui_queue_send_now(s, m->id);
        ImGui::SetCursorScreenPos(ImVec2(bx + btn, y));
        if (ui_icon_button("##drop", ICON_CLOSE, "Remove from the queue", btn) && s) sessui_queue_unqueue(s, m->id);
        char label[512];
        row_label(m, label, sizeof(label));
        const f32 tx = x + px(cm.small * 1.4f), ty = y + px((rh - cm.small) * 0.5f);
        dl->PushClipRect(ImVec2(tx, y), ImVec2(bx - cm.pad * 0.5f, y + rh), true);
        dl->AddText(g_fonts.regular, cm.small, ImVec2(tx, ty), m->compact ? dim : fg, label);
        dl->PopClipRect();
        // The whole message on hover (the row shows only what fits).
        ImGui::SetCursorScreenPos(ImVec2(tx, y));
        ImGui::InvisibleButton("##text", ImVec2(bx - tx > 1 ? bx - tx : 1, rh));
        if (ImGui::IsItemHovered() && m->text[0] && ui_begin_tooltip()) {
            ImGui::PushTextWrapPos(px(cm.size * 36.0f));
            ImGui::TextUnformatted(m->text, m->text + strnlen(m->text, 4000));
            ImGui::PopTextWrapPos();
            ui_end_tooltip();
        }
        ImGui::PopID();
    }
    if (v.total > v.shown) {
        char more[48];
        snprintf(more, sizeof(more), "+%u more queued", v.total - v.shown);
        dl->AddText(g_fonts.regular, cm.small, ImVec2(x + px(cm.small * 1.4f), y + px((cm.small_h - cm.small) * 0.5f)), dim, more);
    }
    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + ImGui::GetStyle().ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
}
