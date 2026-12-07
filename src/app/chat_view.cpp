// The "Chat" panel (app/chat_view.h): a virtualized message list — per-message heights cached per width, exact
// heights measured within a per-frame time budget (estimates until then), only visible messages laid out and
// drawn, the scroll position anchored to the first visible message while heights settle, sticky bottom — plus the
// composer below it.
#include "app/app.h"
#include "app/chat_find.h"
#include "app/chat_internal.h"
#include "app/demo_transcript.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/prompt_cards.h"
#include "app/text_select.h"
#include "app/theme.h"
#include "zc/timer.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static ChatState s_state;

ChatState* chat_state() { return &s_state; }
ChatComposerModel* chat_composer_model() { return &s_state.model; }
const Transcript* chat_transcript() { return s_state.transcript ? s_state.transcript : demo_transcript(); }

static bool s_demo_running;
const StreamAccum* chat_live() {
    if (s_state.transcript) return s_state.live;
    return demo_live(&s_demo_running);
}
bool chat_running() { return s_state.transcript ? s_state.running : s_demo_running; }

void chat_set_transcript(const Transcript* t) {
    if (t != s_state.transcript) ++s_state.gen;
    s_state.transcript = t;
}
void chat_transcript_reset() { ++s_state.gen; }
void chat_set_live(const StreamAccum* live, bool running) {
    s_state.live = live;
    s_state.running = running;
}
void chat_set_send_handler(ChatSendFn fn, void* user) {
    s_state.send_fn = fn;
    s_state.send_user = user;
}
void chat_set_stop_handler(void (*fn)(void*), void* user) {
    s_state.stop_fn = fn;
    s_state.stop_user = user;
}
void chat_scroll_to_bottom() { s_state.scroll_bottom = true; }

// ---- message views -------------------------------------------------------------------------------------

static Vec<ChatPart> s_parts;       // scratch for the message being drawn

static u64 part_key(u32 part_index) { return ((u64)(s_state.gen + 1) << 40) | (u64)(part_index + 1); }

static void tr_part_view(const Transcript* t, u32 global, ChatPart* v) {
    const Part* p = &t->parts.data[global];
    *v = {};
    v->kind = p->kind;
    v->flags = p->flags;
    v->text = tr_s(t, p->text);
    v->text_len = (u32)strlen(v->text);
    v->id = tr_s(t, p->id);
    v->name = tr_s(t, p->name);
    if (p->kind == PART_IMAGE || p->kind == PART_DOCUMENT) v->data = tr_s(t, p->data);
    v->args = tr_s(t, p->args);
    v->args_len = (u32)strlen(v->args);
    v->key = part_key(global);
    v->seq = global;
}

static ChatMsg msg_view(const Transcript* t, u32 i) {
    const Msg* m = &t->msgs.data[i];
    s_parts.count = 0;
    vec_reserve(&s_parts, m->part_count);
    for (u32 k = 0; k < m->part_count && s_parts.count < s_parts.cap; ++k) tr_part_view(t, m->first_part + k, &s_parts.data[s_parts.count++]);
    ChatMsg v = {};
    v.index = i;
    v.role = m->role;
    v.stop = m->stop;
    v.model = tr_s(t, m->model);
    v.usage = m->usage;
    v.time_ms = m->time_ms;
    v.effort = m->effort;
    v.provider = m->provider;
    v.account = m->account;
    v.parts = s_parts.data;
    v.part_count = s_parts.count;
    return v;
}

ChatMsg chat_msg_view(const Transcript* t, u32 i) { return msg_view(t, i); }

static ChatPart s_live_parts[STREAM_MAX_BLOCKS + 1];

static void live_part_view(const StreamAccum* a, u32 b, ChatPart* v) {
    const StreamBlock* sb = &a->blocks[b];
    *v = {};
    v->kind = sb->kind;
    v->flags = sb->flags;
    v->open = sb->open;
    if (sb->kind == PART_TOOL_CALL) {
        v->args = sb->text.data ? sb->text.data : "";
        v->args_len = sb->text.count ? (u32)strlen(v->args) : 0;
        v->text = "";
    } else {
        v->text = sb->text.data ? sb->text.data : "";
        v->text_len = sb->text.count ? (u32)strlen(v->text) : 0;
    }
    v->id = sb->id;
    v->name = sb->name;
    v->key = (1ull << 62) | ((u64)s_state.gen << 32) | (u64)(b + 1);
    v->seq = chat_transcript()->parts.count + b;
}

bool chat_seq_part(u32 seq, ChatPart* out) {
    const Transcript* t = chat_transcript();
    if (seq < t->parts.count) {
        tr_part_view(t, seq, out);
        return true;
    }
    const StreamAccum* a = chat_live();
    const u32 b = seq - t->parts.count;
    if (!a || seq == ~0u || b >= a->count || b >= STREAM_MAX_BLOCKS) return false;
    live_part_view(a, b, out);
    return true;
}

static ChatMsg live_view(const StreamAccum* a) {
    u32 n = 0;
    for (u32 b = 0; b < a->count && b < STREAM_MAX_BLOCKS; ++b) live_part_view(a, b, &s_live_parts[n++]);
    if (a->error && a->error_msg[0]) {
        ChatPart* v = &s_live_parts[n++];
        *v = {};
        v->kind = PART_NOTICE;
        v->flags = PF_ERROR;
        v->text = a->error_msg;
        v->text_len = (u32)strlen(a->error_msg);
        v->key = (1ull << 62) | 0xFFFF;
        v->seq = ~0u;
    }
    ChatMsg v = {};
    v.index = ~0u;
    v.role = ROLE_ASSISTANT;
    v.stop = a->stop;
    v.live = true;
    v.model = a->model;
    v.usage = a->usage;
    v.effort = EFF_DEFAULT;
    v.parts = s_live_parts;
    v.part_count = n;
    return v;
}

ChatMsg chat_live_view(const StreamAccum* a) { return live_view(a); }

// ---- height cache --------------------------------------------------------------------------------------

namespace {
struct MsgLayout {
    f32 h;          // best known height (exact or estimated)
    f32 w;          // width it was measured at
    u32 parts;      // part count it was measured with
    bool exact;
};
struct ListState {
    Vec<MsgLayout> layout;      // per transcript message
    MsgLayout live;
    const Transcript* tr;
    u32 gen;
    f32 font;                   // body size the layout was made with
    f32 prev_scroll;            // scroll we set last frame
    u32 anchor;                 // first visible message last frame
    f32 anchor_off;             // scroll - its top
    bool stick;                 // pinned to the bottom
    bool anchor_valid;
};
}  // namespace

static f32 s_force_scroll = -1.0f;      // dev: initial scroll position

// Dev: ADE_CHAT_PERF=<file> writes list timings at exit (2000-message checks).
static f64 s_perf_sum, s_perf_max;
static u32 s_perf_frames;

static ListState s_list = { {}, {}, nullptr, 0, 0.0f, 0.0f, 0, 0.0f, true, false };

static f32 estimate(const Transcript* t, u32 i, f32 w, const ChatMetrics& cm) {
    const Msg* m = &t->msgs.data[i];
    f32 h = 0.0f;
    const f32 chars_per_line = w / (cm.size * 0.5f) > 8 ? w / (cm.size * 0.5f) : 8;
    for (u32 k = 0; k < m->part_count; ++k) {
        const Part* p = tr_part(t, i, k);
        if (p->kind == PART_TEXT) h += cm.line_h * (1.0f + (f32)strlen(tr_s(t, p->text)) / chars_per_line) + cm.gap;
        else if (p->kind != PART_TOOL_RESULT) h += cm.line_h + cm.gap;
    }
    return px(h);
}

void chat_layout_invalidate() {
    for (u32 i = 0; i < s_list.layout.count; ++i) s_list.layout.data[i].exact = false;
}

static f32 measure_msg(const Transcript* t, u32 i, f32 w) {
    const ChatMsg v = msg_view(t, i);
    return chat_msg_draw(&v, ImVec2(0, 0), w, true);
}

// ---- list ----------------------------------------------------------------------------------------------

static f32 msg_gap(const ChatMetrics& cm) { return px(cm.size * 1.3f); }

static void draw_list(const Transcript* t, const StreamAccum* live, f32 col_x_off, f32 col_w) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    const ChatMetrics cm = chat_metrics();
    const f32 gap = msg_gap(cm), top_pad = px(cm.size * 0.8f), bottom_pad = px(cm.size * 1.0f);
    ListState* L = &s_list;
    const u32 n = t->msgs.count;

    // Reset on a different transcript / truncation / font change; keep estimates across width changes.
    if (L->tr != t || L->gen != s_state.gen || n < L->layout.count || L->font != cm.size) {
        const bool same_tr = (L->tr == t && L->gen == s_state.gen && n >= L->layout.count);
        L->layout.count = 0;
        L->live = {};
        L->tr = t;
        L->gen = s_state.gen;
        L->font = cm.size;
        if (!same_tr) {
            L->anchor_valid = false;
            L->stick = true;
        } else {
            L->anchor_off = 0.0f;
        }
    }
    if (L->layout.count < n) {
        const u32 old = L->layout.count;
        if (!vec_reserve(&L->layout, n)) return;
        for (u32 i = old; i < n; ++i) L->layout.data[i] = { estimate(t, i, col_w, cm), col_w, t->msgs.data[i].part_count, false };
        L->layout.count = n;
        if (old) for (u32 i = old >= 2 ? old - 2 : 0; i < old; ++i) L->layout.data[i].exact = false;   // tool results arrive later
    }
    for (u32 i = 0; i < n; ++i) {
        MsgLayout* ml = &L->layout.data[i];
        if (ml->w != col_w) {
            if (ml->w > 0) ml->h = px(ml->h * (0.35f + 0.65f * ml->w / col_w));    // rough re-wrap estimate
            ml->w = col_w;
            ml->exact = false;
        }
        if (ml->parts != t->msgs.data[i].part_count) {
            ml->parts = t->msgs.data[i].part_count;
            ml->exact = false;
        }
    }
    // Exact heights for estimated messages, newest first, within a time budget.
    const f64 t0 = timer_now();
    bool pending = false;
    for (u32 i = n; i-- > 0;) {
        MsgLayout* ml = &L->layout.data[i];
        if (ml->exact) continue;
        if (timer_now() - t0 > 0.004) { pending = true; break; }
        ml->h = measure_msg(t, i, col_w);
        ml->exact = true;
    }

    // Tops: zero-height messages (tool results shown in their call rows) take no space; consecutive assistant
    // messages of one turn sit closer together.
    static Vec<f32> tops;
    if (!vec_reserve(&tops, n + 1)) return;
    const f32 turn_gap = cm.gap;
    auto gap_before = [&](u8 prev_role, u8 role) { return prev_role == 0xFF ? 0.0f : (prev_role == ROLE_ASSISTANT && role == ROLE_ASSISTANT) ? turn_gap : gap; };
    f32 total = top_pad;
    u8 prev_role = 0xFF;
    for (u32 i = 0; i < n; ++i) {
        const f32 h = L->layout.data[i].h;
        if (h > 0.0f) total += gap_before(prev_role, t->msgs.data[i].role);
        tops.data[i] = total;
        if (h > 0.0f) {
            total += h;
            prev_role = t->msgs.data[i].role;
        }
    }
    f32 live_top = total + (live ? gap_before(prev_role, ROLE_ASSISTANT) : 0.0f);
    if (live && L->live.h > 0.0f) total = live_top + L->live.h;
    // Permission / question card after the last message.
    const f32 tail_h = prompt_cards_draw(ImVec2(0, 0), col_w, true);
    const f32 tail_gap = n || live ? gap : 0.0f;
    if (tail_h > 0.0f) total += tail_gap + tail_h;
    total = ceilf(total + bottom_pad);

    // Scroll: user delta since last frame, anchored to the first visible message, or pinned to the bottom.
    const f32 view_h = win->InnerRect.GetHeight();
    const f32 begin_scroll = win->Scroll.y;
    u32 first_vis = n;
    for (u32 i = 0; i < n; ++i)
        if (L->layout.data[i].h > 0.0f && tops.data[i] + L->layout.data[i].h > begin_scroll) { first_vis = i; break; }
    chat_find_sync(t, live, first_vis);

    u32 find_msg = 0;
    f32 find_ry0 = 0.0f, find_ry1 = 0.0f;
    bool find_step = false;
    const bool find_req = chat_find_take_scroll(t, live, col_w, &find_msg, &find_ry0, &find_ry1, &find_step);
    if (find_req) {
        if (find_msg < n && !L->layout.data[find_msg].exact) {
            L->layout.data[find_msg].h = measure_msg(t, find_msg, col_w);
            L->layout.data[find_msg].exact = true;
            total = top_pad;
            prev_role = 0xFF;
            for (u32 i = 0; i < n; ++i) {
                const f32 h = L->layout.data[i].h;
                if (h > 0.0f) total += gap_before(prev_role, t->msgs.data[i].role);
                tops.data[i] = total;
                if (h > 0.0f) {
                    total += h;
                    prev_role = t->msgs.data[i].role;
                }
            }
            live_top = total + (live ? gap_before(prev_role, ROLE_ASSISTANT) : 0.0f);
            if (live && L->live.h > 0.0f) total = live_top + L->live.h;
            if (tail_h > 0.0f) total += tail_gap + tail_h;
            total = ceilf(total + bottom_pad);
        } else if (find_msg == CHAT_MATCH_LIVE && live) {
            const ChatMsg lv = live_view(live);
            L->live.h = chat_msg_draw(&lv, ImVec2(0, 0), col_w, true);
            total = live_top + L->live.h;
            if (tail_h > 0.0f) total += tail_gap + tail_h;
            total = ceilf(total + bottom_pad);
        }
    }
    const f32 anchor_top = L->anchor < n ? tops.data[L->anchor] : 0.0f;

    // ImGui rounds and clamps Scroll.y to last frame's content at Begin: only movement beyond that is the user's.
    const f32 prev = floorf(L->prev_scroll + 0.5f);
    const f32 expected = prev < win->ScrollMax.y ? prev : win->ScrollMax.y;
    const f32 user_delta = begin_scroll - expected;
    const f32 max_scroll = total > view_h ? total - view_h : 0.0f;
    if (user_delta < -0.5f) L->stick = false;
    if (s_state.scroll_bottom) {
        L->stick = true;
        s_state.scroll_bottom = false;
    }
    f32 scroll = begin_scroll;
    if (L->stick) scroll = max_scroll;
    else if (L->anchor_valid && L->anchor < n) scroll = anchor_top + L->anchor_off + user_delta;
    if (scroll > max_scroll) scroll = max_scroll;
    if (scroll < 0) scroll = 0;
    if (find_req && (find_msg < n || (find_msg == CHAT_MATCH_LIVE && live))) {
        const f32 mtop = find_msg == CHAT_MATCH_LIVE ? live_top : tops.data[find_msg];
        const f32 my0 = mtop + find_ry0, my1 = mtop + find_ry1;
        const f32 margin = cm.line_h < view_h * 0.2f ? cm.line_h : 0.0f;
        if (my0 < scroll + margin || my1 > scroll + view_h - margin) {
            scroll = my0 - view_h * 0.32f;
            if (scroll > max_scroll) scroll = max_scroll;
            if (scroll < 0.0f) scroll = 0.0f;
            L->stick = false;
            L->anchor_valid = false;
        }
    }
    if (s_force_scroll >= 0.0f && ImGui::GetFrameCount() < 40) scroll = s_force_scroll < max_scroll ? s_force_scroll : max_scroll;
    scroll = floorf(scroll + 0.5f);
    if (scroll > max_scroll) scroll = max_scroll;
    if (!find_req && scroll >= max_scroll - 1.0f && user_delta >= 0.0f) L->stick = true;
    win->Scroll.y = scroll;
    const ImVec2 origin(win->DC.CursorStartPos.x + col_x_off, win->DC.CursorStartPos.y + begin_scroll - scroll);

    // Text selection (content space = relative to origin). Copying lays out every selected message this frame.
    const bool copying = textsel_begin((u64)(uintptr_t)t ^ ((u64)s_state.gen << 48), origin);
    if (textsel_has() && ImGui::IsWindowHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
        chat_msg_menu_request(~0u);     // a user message drawn below replaces it with its own menu

    // Visible messages, laid out sequentially from the first one in view (drawn heights are exact).
    f32 view_top = scroll - cm.size * 4, view_bottom = scroll + view_h + cm.size * 4;
    if (copying) {
        f32 s0, s1;
        textsel_range(&s0, &s1);
        if (s0 < view_top) view_top = s0;
        if (s1 > view_bottom) view_bottom = s1;
    }
    u32 first = n;
    for (u32 i = 0; i < n; ++i)
        if (tops.data[i] + L->layout.data[i].h >= view_top) { first = i; break; }
    f32 y = first < n ? tops.data[first] : total;
    prev_role = 0xFF;
    u32 anchor = n;
    f32 anchor_off = 0.0f;
    u32 i = first;
    for (; i < n && y <= view_bottom; ++i) {
        const ChatMsg v = msg_view(t, i);
        const f32 at = y + (i == first ? 0.0f : gap_before(prev_role, v.role));
        const f32 h = chat_msg_draw(&v, ImVec2(origin.x, origin.y + at), col_w, false);
        MsgLayout* ml = &L->layout.data[i];
        ml->h = h;
        ml->exact = true;
        if (h <= 0.0f) continue;
        if (anchor == n && at + h > scroll) {
            anchor = i;
            anchor_off = scroll - at;
        }
        y = at + h;
        prev_role = v.role;
    }
    const bool through = i == n;        // every message up to the end was drawn: follow the drawn positions
    f32 end_y = through ? y : 0.0f;
    if (live) {
        const f32 ly = first < n && prev_role != 0xFF ? y + gap_before(prev_role, ROLE_ASSISTANT) : live_top;
        if (ly <= view_bottom) {
            const ChatMsg v = live_view(live);
            L->live.h = chat_msg_draw(&v, ImVec2(origin.x, origin.y + ly), col_w, false);
        }
        end_y = ly + L->live.h;
    }
    if (tail_h > 0.0f) {
        const f32 ty = (through || live ? end_y : total - bottom_pad - tail_h - tail_gap) + tail_gap;
        if (ty <= view_bottom) prompt_cards_draw(ImVec2(origin.x, origin.y + ty), col_w, false);
    }
    if (n == 0 && !live) {
        const char* hint = chat_subview() ? "Waiting for output\xE2\x80\xA6" : "Start a conversation below.";
        const f32 tw = text_width(g_fonts.regular, cm.size, hint, hint + strlen(hint));
        ImGui::GetWindowDrawList()->AddText(g_fonts.regular, cm.size, ImVec2(origin.x + (col_w - tw) * 0.5f, origin.y + view_h * 0.4f),
                                            col32(g_pal.on_surface_variant), hint);
    }
    textsel_end();
    L->anchor = anchor < n ? anchor : 0;
    L->anchor_off = anchor_off;
    L->anchor_valid = anchor < n;
    L->prev_scroll = scroll;
    // Content extent for the scrollbar (recomputed next frame from the updated heights). ImGui measures it from
    // CursorStartPos, which Begin placed at begin_scroll: measured from `origin` (at `scroll`) a jump to the bottom
    // would report total - (scroll - begin_scroll), i.e. nothing to scroll, and the wheel would pass the list by.
    ImGui::SetCursorScreenPos(ImVec2(origin.x, win->DC.CursorStartPos.y + total - 1));
    ImGui::Dummy(ImVec2(1, 1));
    if (pending) app_wake_in(0.0);
}

// Demo mode extras: example selectors; ADE_CHAT_SCROLL=top|<pixels> starts scrolled there (screenshots).
static void demo_setup() {
    static bool done;
    if (done || s_state.transcript) return;
    done = true;
    if (!s_state.model.sel[CHAT_SEL_MODEL].count) demo_composer(&s_state.model);
    // Show the expanded looks: the first thinking block, the file read and the failing grep.
    const Transcript* t = demo_transcript();
    bool thought = false;
    for (u32 i = 0; i < t->parts.count && i < 64; ++i) {
        const Part* p = &t->parts.data[i];
        const char* id = tr_s(t, p->id);
        if ((p->kind == PART_THINKING && !thought) || (p->kind == PART_TOOL_CALL && (!strcmp(id, "toolu_01") || !strcmp(id, "toolu_02")))) {
            chat_part_toggle(part_key(i));
            thought |= p->kind == PART_THINKING;
            ChatRun r;
            if (chat_run_find(i, &r) && !chat_part_open(r.key)) chat_part_toggle(r.key);   // and the group they're in
        }
    }
    char v[8];
    const DWORD n = GetEnvironmentVariableA("ADE_CHAT_SCROLL", v, sizeof(v));
    if (n > 0 && n < sizeof(v) && (!strcmp(v, "top") || atoi(v) > 0)) {
        s_force_scroll = (f32)atoi(v);
        s_list.stick = false;
        s_list.tr = demo_transcript();
        s_list.gen = s_state.gen;
        s_list.font = chat_metrics().size;
    }
}

PANEL(draw_chat, "Chat", DOCK_CENTER) {
    chat_tabs_draw();
    if (!chat_session_begin()) {
        chat_find_frame_begin(false, 0.0f);
        chat_empty_draw();
        return;
    }
    if (!s_state.transcript) demo_setup();
    const Transcript* t = chat_transcript();
    const StreamAccum* live = chat_live();
    const ChatMetrics cm = chat_metrics();
    const ImGuiStyle& style = ImGui::GetStyle();
    const f32 col_max = px(cm.size * 52.0f);
    const f32 list_w = ImGui::GetContentRegionAvail().x;       // the overlay scrollbar sits in the card's padding
    const f32 col_w = list_w > col_max ? col_max : list_w;
    const f32 col_off = px((list_w - col_w) * 0.5f);
    chat_find_frame_begin(true, col_w);
    const bool sub = chat_subview() != nullptr;        // a subagent's transcript in place of the chat's: read only
    if (sub) {
        const f32 head_h = chat_subview_header_height();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        chat_subview_header_draw(col_w, head_h);
    } else {
        const f32 todo_h = chat_todos_height(col_w);
        if (todo_h > 0.0f) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
            chat_todos_draw(col_w, todo_h);
        }
        const f32 bg_h = chat_bgjobs_height(col_w);
        if (bg_h > 0.0f) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
            chat_bgjobs_draw(col_w, bg_h);
        }
    }
    const f32 find_h = chat_find_height(col_w);
    if (find_h > 0.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        chat_find_draw_bar(col_w, find_h);
    }
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const f32 comp_w = col_w;
    const bool blocked = !sub && chat_composer_blocked();
    AgentSession* sess = sub ? nullptr : chat_session_current();
    if (!blocked && sess) chat_selectors_begin(sess);
    const f32 comp_h = sub ? 0.0f : blocked ? chat_blocked_height() : chat_composer_height(comp_w, avail.y * 0.4f);
    const f32 prs_h = sub ? 0.0f : chat_prs_height(col_w);
    const f32 suggest_h = blocked || sub ? 0.0f : chat_suggest_height(col_w);
    const f32 queue_h = sub ? 0.0f : chat_queue_height(col_w);
    const f32 subs_h = sub ? 0.0f : chat_subs_height(col_w);
    const f32 status_h = sub ? 0.0f : chat_status_height();
    const f32 bottom_margin = sub ? 0.0f : px(cm.pad);      // the composer floats above the card's bottom edge
    const f32 gaps = (sub ? 0.0f : 1.0f) + (prs_h > 0 ? 1.0f : 0.0f) + (suggest_h > 0 ? 1.0f : 0.0f) + (queue_h > 0 ? 1.0f : 0.0f) +
                     (subs_h > 0 ? 1.0f : 0.0f) + (status_h > 0 ? 1.0f : 0.0f);
    const f32 list_h = avail.y - comp_h - prs_h - suggest_h - queue_h - subs_h - status_h - bottom_margin - style.ItemSpacing.y * gaps;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool list_visible = ImGui::BeginChild("##chat_list", ImVec2(avail.x, list_h > 1 ? list_h : 1), ImGuiChildFlags_None);
    ImGui::PopStyleVar();       // taken at Begin; popped so tooltips in the list keep their padding
    if (list_visible) {
        const f64 p0 = timer_now();
        draw_list(t, live, col_off, col_w);
        const f64 dt = timer_now() - p0;
        if (ImGui::GetFrameCount() > 20) {
            s_perf_sum += dt;
            if (dt > s_perf_max) s_perf_max = dt;
            ++s_perf_frames;
        }
    }
    ImGui::EndChild();
    if (suggest_h > 0.0f) {         // replies belong to the last message, so they sit right under it
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        chat_suggest_draw(col_w, suggest_h);
    }
    if (prs_h > 0.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        chat_prs_draw(col_w, prs_h);
    }
    if (queue_h > 0.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        chat_queue_draw(col_w, queue_h);
    }
    if (subs_h > 0.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        chat_subs_draw(col_w, subs_h);
    }
    if (status_h > 0.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        chat_status_draw(col_w, status_h);
    }
    if (sub) {
        chat_subview_escape();
    } else {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + col_off);
        if (blocked) {
            chat_blocked_draw(comp_w, comp_h);
        } else {
            chat_composer_draw(comp_w, comp_h);
            if (sess) chat_selectors_end(sess);
        }
    }
    chat_rewind_draw();
    chat_session_end();
    chat_subs_flush();
}

APP_HOOK(chat_perf_report, HOOK_SHUTDOWN) {
    char path[512];
    const DWORD n = GetEnvironmentVariableA("ADE_CHAT_PERF", path, sizeof(path));
    if (!n || n >= sizeof(path)) return;
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "messages %u frames %u avg %.3f ms max %.3f ms\n", chat_transcript()->msgs.count, s_perf_frames,
            s_perf_frames ? s_perf_sum * 1000.0 / s_perf_frames : 0.0, s_perf_max * 1000.0);
    fclose(f);
}