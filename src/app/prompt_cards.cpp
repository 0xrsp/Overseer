// Permission / question cards at the end of the chat (app/prompt_cards.h). Measure and draw share the code like the
// message renderer; answers are queued (session_ui.h) because the session's read lock is held while drawing.
#include "app/prompt_cards.h"
#include "app/app.h"
#include "app/chat_internal.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "app/theme.h"
#include "app/icons.h"
#include "app/ui_widgets.h"
#include "core/str.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <string.h>

namespace {
struct CardState {
    u64 ask;                // identity of the ask on screen (hash); 0 = none
    bool focus;             // Enter / Esc act on the card
    bool args_open;
    bool checked[8];
    char deny[512];
    char answer[2048];
    Vec<char> pretty;       // arguments, pretty-printed
    bool demo_answered;
};
}  // namespace

static CardState s_card;

static u64 hash_bytes(u64 h, const char* s) {
    for (; *s; ++s) h = (h ^ (u8)*s) * 0x100000001b3ull;
    return h;
}

// A new ask: reset the inputs, take focus and bring it into view.
static void track(u64 id, const char* args) {
    if (id == s_card.ask) return;
    s_card.ask = id;
    s_card.focus = true;
    s_card.args_open = false;
    memset(s_card.checked, 0, sizeof(s_card.checked));
    s_card.deny[0] = s_card.answer[0] = 0;
    s_card.pretty.count = 0;
    if (args && args[0]) sui_json_pretty(args, (u32)strlen(args), &s_card.pretty);
    chat_scroll_to_bottom();
}

// ---- demo data -----------------------------------------------------------------------------------------

static const PermissionAsk* demo_permission() {
    static PermissionAsk a;
    if (!a.tool[0]) {
        str_copy(a.tool, sizeof(a.tool), "shell");
        str_copy(a.summary, sizeof(a.summary), "npm run test -- --watch=false src/net");
        str_copy(a.why, sizeof(a.why), "Ask mode: running commands needs your approval.");
        str_copy(a.always_rule, sizeof(a.always_rule), "allow shell npm run test*");
        str_copy(a.args_json, sizeof(a.args_json), "{\"command\":\"npm run test -- --watch=false src/net\",\"timeout_ms\":120000,\"description\":\"Run the net tests\"}");
    }
    return &a;
}

static const QuestionAsk* demo_question() {
    static QuestionAsk q;
    if (!q.question[0]) {
        str_copy(q.question, sizeof(q.question),
                 "The retry settings could live on the client or per request. Which should I implement first?");
        q.option_count = 3;
        str_copy(q.options[0], sizeof(q.options[0]), "Client-wide defaults");
        str_copy(q.options[1], sizeof(q.options[1]), "Per-request overrides");
        str_copy(q.options[2], sizeof(q.options[2]), "Both, defaults first");
    }
    return &q;
}

// ---- drawing helpers -----------------------------------------------------------------------------------

static f32 btn_w(const char* label) { return px(ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2); }

static bool button(const char* label, ImVec2 at, f32 w, ImVec4 fill, ImVec4 text, bool enabled = true) {
    ImGui::SetCursorScreenPos(at);
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, fill);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, theme_mix(fill, text, 0.10f));      // state layers in the label color
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, theme_mix(fill, text, 0.18f));
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    const bool r = ImGui::Button(label, ImVec2(w, ImGui::GetFrameHeight()));
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();
    return r;
}

static void card_frame(ImVec2 pos, f32 w, f32 h, ImVec4 accent) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 round = px(chat_metrics().size * 0.9f);
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), col32(theme_mix(g_pal.container, accent, theme_is_dark() ? 0.06f : 0.04f)), round);
    const ImVec4 border = s_card.focus ? theme_mix(g_pal.outline_variant, accent, 0.8f) : theme_mix(g_pal.outline_variant, accent, 0.35f);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), col32(border), round, s_card.focus ? 1.5f : 1.0f);
}

// Focus follows clicks: inside the card takes it, anywhere else drops it.
static void focus_by_click(ImVec2 pos, f32 w, f32 h) {
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return;
    s_card.focus = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseHoveringRect(pos, ImVec2(pos.x + w, pos.y + h));
}

static f32 title_line(const char* icon, const char* text, ImVec2 at, ImVec4 color, bool measure) {
    const ChatMetrics cm = chat_metrics();
    if (!measure) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ui_icon(dl, ImVec2(at.x + px(cm.size * 0.55f), at.y + px(cm.line_h * 0.5f) - 1), icon, cm.size, col32(color));
        dl->AddText(g_fonts.bold, cm.size, ImVec2(at.x + px(cm.size * 1.4f), at.y), col32(g_pal.on_surface), text);
    }
    return cm.line_h;
}

// ---- permission ----------------------------------------------------------------------------------------

static void answer_permission(AgentSession* s, u8 answer) {
    if (s) sessui_queue_permission(s, answer, answer == PANS_DENY && s_card.deny[0] ? s_card.deny : nullptr);
    else s_card.demo_answered = true;
    s_card.focus = false;
}

static f32 permission_card(AgentSession* s, const PermissionAsk* a, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 pad = cm.pad, inner = w - 2 * pad;
    const f32 mono = px(cm.size * 0.86f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 dim = col32(g_pal.on_surface_variant);
    f32 y = pos.y + pad;
    const f32 x = pos.x + pad;
    char title[128];
    snprintf(title, sizeof(title), "Allow %s?", a->tool);
    y += title_line(ICON_SHIELD, title, ImVec2(x, y), g_pal.warn, measure);
    y += md_draw_plain(a->summary, (u32)strlen(a->summary), g_fonts.mono, mono, col32(g_pal.on_surface), ImVec2(x, y), inner, measure);
    if (a->why[0]) y += px(cm.gap * 0.3f) + md_draw_plain(a->why, (u32)strlen(a->why), g_fonts.regular, cm.small, dim, ImVec2(x, y + px(cm.gap * 0.3f)), inner, measure);
    // Arguments (expandable).
    if (s_card.pretty.count) {
        y += px(cm.gap * 0.4f);
        if (!measure) {
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            if (ImGui::InvisibleButton("##perm_args", ImVec2(text_width(g_fonts.regular, cm.small, "Arguments", nullptr) + cm.small * 1.4f, cm.small_h)))
                s_card.args_open = !s_card.args_open;
            const bool hov = ImGui::IsItemHovered();
            if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::RenderArrow(dl, ImVec2(x, y + px((cm.small_h - cm.small * 0.9f) * 0.5f)), hov ? col32(g_pal.on_surface) : dim,
                               s_card.args_open ? ImGuiDir_Down : ImGuiDir_Right, 0.75f);
            dl->AddText(g_fonts.regular, cm.small, ImVec2(x + px(cm.small * 1.1f), y + px((cm.small_h - cm.small) * 0.5f)), hov ? col32(g_pal.on_surface) : dim, "Arguments");
        }
        y += cm.small_h;
        if (s_card.args_open) {
            const f32 cp = px(cm.pad * 0.6f);
            const f32 h = md_draw_code(s_card.pretty.data, s_card.pretty.count, HL_JSON, mono, ImVec2(x + cp, y + cp), inner - 2 * cp, true);
            if (!measure) {
                dl->AddRectFilled(ImVec2(x, y), ImVec2(x + inner, y + h + 2 * cp), col32(g_pal.code_bg), 4.0f);
                md_draw_code(s_card.pretty.data, s_card.pretty.count, HL_JSON, mono, ImVec2(x + cp, y + cp), inner - 2 * cp, false);
            }
            y += h + 2 * cp + px(cm.gap * 0.3f);
        }
    }
    // Buttons.
    y += cm.gap;
    const f32 bh = ImGui::GetFrameHeight();
    if (!measure) {
        f32 bx = x;
        const char* l1 = "Allow once";
        const char* l2 = "Always allow";
        const char* l3 = "Deny";
        if (button(l1, ImVec2(bx, y), btn_w(l1), g_pal.primary, g_pal.on_primary)) answer_permission(s, PANS_ALLOW_ONCE);
        bx += btn_w(l1) + st.ItemSpacing.x;
        if (button(l2, ImVec2(bx, y), btn_w(l2), theme_mix(g_pal.container, g_pal.on_surface, 0.08f), g_pal.on_surface, a->always_rule[0] != 0)) answer_permission(s, PANS_ALLOW_ALWAYS);
        if (a->always_rule[0]) {
            char tip[400];
            // Harness agents remember "always" themselves; their always_rule is display text, not one of our rules.
            if (strstr(a->always_rule, "(remembered by")) snprintf(tip, sizeof(tip), "%s", a->always_rule);
            else snprintf(tip, sizeof(tip), "Adds the rule \"%s\" to Settings > Permissions.", a->always_rule);
            theme_help(tip);
        }
        bx += btn_w(l2) + st.ItemSpacing.x;
        if (button(l3, ImVec2(bx, y), btn_w(l3), theme_mix(g_pal.container, g_pal.error, theme_is_dark() ? 0.16f : 0.10f), g_pal.error)) answer_permission(s, PANS_DENY);
        bx += btn_w(l3) + st.ItemSpacing.x;
        if (s_card.focus) {
            const char* keys = "Enter allows once \xC2\xB7 Esc denies";
            const f32 kw = text_width(g_fonts.regular, cm.small, keys, nullptr);
            if (bx + kw < x + inner) dl->AddText(g_fonts.regular, cm.small, ImVec2(x + inner - kw, y + px((bh - cm.small) * 0.5f)), dim, keys);
        }
    }
    y += bh;
    if (a->always_rule[0]) {
        char line[400];
        snprintf(line, sizeof(line), "Always allow adds: %s", a->always_rule);
        y += px(cm.gap * 0.4f);
        y += md_draw_plain(line, (u32)strlen(line), g_fonts.regular, cm.small, dim, ImVec2(x, y), inner, measure);
    }
    // Optional deny message.
    y += px(cm.gap * 0.5f);
    if (!measure) {
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::SetNextItemWidth(inner);
        if (ImGui::InputTextWithHint("##deny_msg", "Message for the agent when denying (optional) \xE2\x80\x94 Enter denies", s_card.deny,
                                     sizeof(s_card.deny), ImGuiInputTextFlags_EnterReturnsTrue))
            answer_permission(s, PANS_DENY);
        if (ImGui::IsItemActive()) s_card.focus = true;
    }
    y += bh + pad;
    return y - pos.y;
}

// ---- question ------------------------------------------------------------------------------------------

static void answer_question(AgentSession* s, const QuestionAsk* q, const char* picked) {
    char buf[4096];
    buf[0] = 0;
    if (picked) str_copy(buf, sizeof(buf), picked);
    else {
        for (u32 i = 0; i < q->option_count && i < 8; ++i)
            if (s_card.checked[i]) {
                if (buf[0]) str_append(buf, sizeof(buf), ", ");
                str_append(buf, sizeof(buf), q->options[i]);
            }
        if (s_card.answer[0]) {
            if (buf[0]) str_append(buf, sizeof(buf), "\n\n");
            str_append(buf, sizeof(buf), s_card.answer);
        }
    }
    if (!buf[0]) return;
    if (s) sessui_queue_question(s, buf);
    else s_card.demo_answered = true;
    s_card.focus = false;
}

static f32 question_card(AgentSession* s, const QuestionAsk* q, ImVec2 pos, f32 w, bool measure) {
    const ChatMetrics cm = chat_metrics();
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 pad = cm.pad, inner = w - 2 * pad, x = pos.x + pad;
    f32 y = pos.y + pad;
    y += title_line(ICON_CHAT, q->multiple ? "The agent asks (pick any)" : "The agent asks", ImVec2(x, y), g_pal.primary, measure);
    y += md_draw_plain(q->question, (u32)strlen(q->question), g_fonts.regular, cm.size, col32(g_pal.on_surface), ImVec2(x, y), inner, measure);
    const f32 bh = ImGui::GetFrameHeight();
    const u32 n = q->option_count < 8 ? q->option_count : 8;
    if (n) {
        y += cm.gap;
        f32 bx = x;
        for (u32 i = 0; i < n; ++i) {
            const f32 bw = q->multiple ? px(ImGui::GetFrameHeight() + st.ItemInnerSpacing.x + ImGui::CalcTextSize(q->options[i]).x) : btn_w(q->options[i]);
            const f32 fit = bw < inner ? bw : inner;
            if (bx > x && bx + fit > x + inner) {
                bx = x;
                y += bh + st.ItemSpacing.y;
            }
            if (!measure) {
                ImGui::PushID((int)i);
                if (q->multiple) {
                    ImGui::SetCursorScreenPos(ImVec2(bx, y));
                    ui_checkbox(q->options[i], &s_card.checked[i]);
                } else if (button(q->options[i], ImVec2(bx, y), fit, g_pal.primary_container, g_pal.on_primary_container)) {
                    answer_question(s, q, q->options[i]);
                }
                ImGui::PopID();
            }
            bx += fit + st.ItemSpacing.x * (q->multiple ? 2.0f : 1.0f);
        }
        y += bh;
    }
    // Free-text answer + Send.
    y += cm.gap;
    if (!measure) {
        const char* send = "Send";
        const f32 sw = btn_w(send);
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::SetNextItemWidth(inner - sw - st.ItemSpacing.x);
        const bool entered = ImGui::InputTextWithHint("##q_answer", n ? "Or type an answer" : "Your answer", s_card.answer, sizeof(s_card.answer),
                                                      ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemActive()) s_card.focus = true;
        bool any = s_card.answer[0] != 0;
        for (u32 i = 0; i < n; ++i) any |= s_card.checked[i];
        if (button(send, ImVec2(x + inner - sw, y), sw, g_pal.primary, g_pal.on_primary, any) || (entered && any)) answer_question(s, q, nullptr);
    }
    y += bh + pad;
    return y - pos.y;
}

// ---- entry ---------------------------------------------------------------------------------------------

f32 prompt_cards_draw(ImVec2 pos, f32 w, bool measure) {
    AgentSession* s = chat_session_current();
    const PermissionAsk* perm = nullptr;
    const QuestionAsk* q = nullptr;
    if (s) {
        perm = sess_permission(s);
        if (!perm) q = sess_question(s);
    } else if (!s_card.demo_answered && demo_chat()) {
        if (demo_env("ADE_DEMO_PERMISSION")) perm = demo_permission();
        else if (demo_env("ADE_DEMO_QUESTION")) q = demo_question();
    }
    if (!perm && !q) {
        s_card.ask = 0;
        return 0.0f;
    }
    const u64 id = perm ? hash_bytes(hash_bytes(hash_bytes(0xcbf29ce484222325ull ^ (u64)(uintptr_t)s, perm->tool), perm->summary), perm->args_json)
                        : hash_bytes(0x84222325cbf29ce4ull ^ (u64)(uintptr_t)s, q->question);
    track(id, perm ? perm->args_json : nullptr);
    // Dev (replay screenshots): ADE_DEMO_ANSWER=allow answers real permission asks with "allow once" after ~1 s.
    static f64 s_seen_at;
    static u64 s_seen_id;
    if (s && perm && !measure && demo_env("ADE_DEMO_ANSWER")) {
        if (s_seen_id != id) {
            s_seen_id = id;
            s_seen_at = ImGui::GetTime();
        }
        if (ImGui::GetTime() - s_seen_at > 1.0) answer_permission(s, PANS_ALLOW_ONCE);
        else app_wake_in(0.2);
    }
    const f32 h = perm ? permission_card(s, perm, pos, w, true) : question_card(s, q, pos, w, true);
    if (measure) return h;
    focus_by_click(pos, w, h);
    card_frame(pos, w, h, perm ? g_pal.warn : g_pal.primary);
    ImGui::PushID("prompt_card");
    if (perm) permission_card(s, perm, pos, w, false);
    else question_card(s, q, pos, w, false);
    ImGui::PopID();
    if (perm && s_card.focus && s_card.ask == id && !ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) answer_permission(s, PANS_ALLOW_ONCE);
        else if (ImGui::IsKeyPressed(ImGuiKey_Escape)) answer_permission(s, PANS_DENY);
    }
    return h;
}

// "Always allow" answers leave a rule to persist in the global settings.
APP_HOOK(prompt_cards_rules, HOOK_FRAME) {
    for (u32 i = 0; i < g_sessions.count; ++i) {
        char rule[CONFIG_RULE_LEN];
        while (sess_take_new_rule(g_sessions.open[i].s, rule, sizeof(rule))) {
            bool dup = false;
            for (u32 r = 0; r < g_config.rule_count && !dup; ++r) dup = !strcmp(g_config.rules[r], rule);
            if (dup) continue;
            if (g_config.rule_count == CONFIG_RULE_MAX) {
                sessui_flash("Permission rule list is full; the rule wasn't saved.", true);
                break;
            }
            str_copy(g_config.rules[g_config.rule_count++], CONFIG_RULE_LEN, rule);
            state_config_changed();
            char msg[CONFIG_RULE_LEN + 32];
            snprintf(msg, sizeof(msg), "Rule added: %s", rule);
            sessui_flash(msg, false);
        }
    }
}
