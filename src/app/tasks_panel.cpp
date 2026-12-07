// Header tasks indicator, dropdown, and floating task detail dialog (app/tasks_header.h).
// Lists background commands (agent/bgjobs.h, including harness background tasks), subagents / workers, and
// agent-started chats (app/subagents.h) across every open session, grouped by type (Commands, Subagents, Agent
// chats; running first, active chat first). Clicking a command opens its live detail dialog; clicking a subagent
// or agent chat opens it.
#include "app/tasks_header.h"
#include "app/app.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "llm/transcript.h"
#include "zc/str.h"
#include "zc/timer.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

constexpr f64 DETAIL_REFRESH_S = 0.25;      // output copies of the selected task at most this often
constexpr u32 TASKS_BG_PER_SESS = BGJOB_MAX + 16;   // native + harness ext jobs

namespace {
struct CmdEntry {
    u32 open;                   // index in g_sessions.open
    char chat[128];             // owning session's title
    BgJobInfo job;
};

struct SubEntry {
    u32 open;                   // index in g_sessions.open
    char chat[128];             // owning session's title
    SubItem item;
};

struct TaskSel {
    AgentSession* s;            // null = nothing selected
    char project[20], session[32];      // tell a reused session pointer apart
    u32 id;
    bool open;
    BgJobInfo info;
    Vec<char> command, cwd, output;
    u64 seen_bytes;             // output size of the last copy
    u8 seen_state;
    f64 copied_at;
    bool stick;                 // output view follows new lines
    f32 prev_max;               // its scroll range last frame
};
}  // namespace

static CmdEntry s_cmds[APP_SESSIONS_MAX * TASKS_BG_PER_SESS];
static SubEntry s_subagents[APP_SESSIONS_MAX * SUBS_MAX];
static SubEntry s_agent_chats[APP_SESSIONS_MAX * SUBS_MAX];
static u32 s_cmd_count, s_cmd_running;
static u32 s_subagent_count, s_subagent_running;
static u32 s_chat_sub_count, s_chat_sub_running;
static u32 s_running, s_total, s_chat_sources;
static TaskSel s_sel;
static bool s_dd_open;

static f32 S(f32 v) { return px(v * theme_scale()); }

// ---- data ----------------------------------------------------------------------------------------------

static void collect_session(u32 i) {
    AgentSession* s = g_sessions.open[i].s;
    if (!s) return;
    BgJobInfo rows[TASKS_BG_PER_SESS];
    const u32 n = sess_bg_list(s, rows, TASKS_BG_PER_SESS, nullptr);
    SubItem subs[SUBS_MAX];
    const u32 ns = subs_list(i, false, subs, SUBS_MAX, nullptr);
    if (!n && !ns) return;

    char chat_title[128];
    sess_lock_read(s);
    const SessionHeader* h = sess_header(s);
    str_copy(chat_title, sizeof(chat_title), h && h->title[0] ? h->title : "Untitled");
    sess_unlock_read(s);

    bool added = false;
    for (u32 k = 0; k < n && s_cmd_count < ARRAY_COUNT(s_cmds); ++k) {
        CmdEntry* e = &s_cmds[s_cmd_count++];
        e->open = i;
        str_copy(e->chat, sizeof(e->chat), chat_title);
        e->job = rows[k];
        if (rows[k].state == BGJ_RUNNING) ++s_cmd_running;
        added = true;
    }
    for (u32 k = 0; k < ns; ++k) {
        if (subs[k].kind == SUBK_CHAT) {
            if (s_chat_sub_count >= ARRAY_COUNT(s_agent_chats)) continue;
            SubEntry* e = &s_agent_chats[s_chat_sub_count++];
            e->open = i;
            str_copy(e->chat, sizeof(e->chat), chat_title);
            e->item = subs[k];
            if (subs[k].running) ++s_chat_sub_running;
            added = true;
        } else {
            if (s_subagent_count >= ARRAY_COUNT(s_subagents)) continue;
            SubEntry* e = &s_subagents[s_subagent_count++];
            e->open = i;
            str_copy(e->chat, sizeof(e->chat), chat_title);
            e->item = subs[k];
            if (subs[k].running) ++s_subagent_running;
            added = true;
        }
    }
    if (added) ++s_chat_sources;
}

// Stable partition: running entries before finished ones, preserving active-chat-first order inside each half.
static void sort_cmds() {
    for (u32 i = 1; i < s_cmd_count; ++i) {
        const CmdEntry cur = s_cmds[i];
        if (cur.job.state != BGJ_RUNNING) continue;
        u32 j = i;
        while (j > 0 && s_cmds[j - 1].job.state != BGJ_RUNNING) {
            s_cmds[j] = s_cmds[j - 1];
            --j;
        }
        s_cmds[j] = cur;
    }
}

static void sort_subs(SubEntry* arr, u32 count) {
    for (u32 i = 1; i < count; ++i) {
        const SubEntry cur = arr[i];
        if (!cur.item.running) continue;
        u32 j = i;
        while (j > 0 && !arr[j - 1].item.running) {
            arr[j] = arr[j - 1];
            --j;
        }
        arr[j] = cur;
    }
}

// Collects across all open sessions (shown session first, then tab order) and groups by type.
static void collect() {
    s_cmd_count = s_cmd_running = 0;
    s_subagent_count = s_subagent_running = 0;
    s_chat_sub_count = s_chat_sub_running = 0;
    s_running = s_total = s_chat_sources = 0;
    const u32 n = g_sessions.count < APP_SESSIONS_MAX ? g_sessions.count : APP_SESSIONS_MAX;
    const i32 a = g_sessions.active;
    if (a >= 0 && (u32)a < n) collect_session((u32)a);
    for (u32 i = 0; i < n; ++i)
        if ((i32)i != a) collect_session(i);
    sort_cmds();
    sort_subs(s_subagents, s_subagent_count);
    sort_subs(s_agent_chats, s_chat_sub_count);
    s_running = s_cmd_running + s_subagent_running + s_chat_sub_running;
    s_total = s_cmd_count + s_subagent_count + s_chat_sub_count;
}

static void sel_clear() {
    vec_free(&s_sel.command);
    vec_free(&s_sel.cwd);
    vec_free(&s_sel.output);
    s_sel = {};
}

// The selected task's row this frame, null when its session was closed or the task is gone.
static const BgJobInfo* sel_find() {
    if (!s_sel.s) return nullptr;
    for (u32 i = 0; i < s_cmd_count; ++i) {
        const OpenSession* o = &g_sessions.open[s_cmds[i].open];
        if (o->s != s_sel.s || strcmp(o->project, s_sel.project) || strcmp(o->id, s_sel.session)) continue;
        if (s_cmds[i].job.id == s_sel.id) return &s_cmds[i].job;
    }
    return nullptr;
}

// Copies the command / folder / output again when the output grew, the state changed, or an external task is live.
static bool sel_refresh(const BgJobInfo* cur) {
    const f64 now = timer_now();
    const bool ext_live = cur->external && cur->state == BGJ_RUNNING;
    const bool changed = ext_live || cur->out_bytes != s_sel.seen_bytes || cur->state != s_sel.seen_state;
    const bool due = cur->state != s_sel.seen_state || now - s_sel.copied_at >= DETAIL_REFRESH_S;
    s_sel.info = *cur;
    if (!changed) return true;
    if (!due) {
        app_wake_in(DETAIL_REFRESH_S);
        return true;
    }
    if (!sess_bg_detail(s_sel.s, s_sel.id, &s_sel.info, &s_sel.command, &s_sel.cwd, &s_sel.output)) return false;
    s_sel.seen_bytes = s_sel.info.out_bytes;
    s_sel.seen_state = s_sel.info.state;
    s_sel.copied_at = now;
    return true;
}

static void sel_set(const OpenSession* o, const BgJobInfo* j) {
    if (s_sel.s == o->s && s_sel.id == j->id && s_sel.open) return;
    sel_clear();
    s_sel.s = o->s;
    str_copy(s_sel.project, sizeof(s_sel.project), o->project);
    str_copy(s_sel.session, sizeof(s_sel.session), o->id);
    s_sel.id = j->id;
    s_sel.open = true;
    s_sel.seen_bytes = ~0ull;
    s_sel.seen_state = 0xFF;
    s_sel.stick = true;
    if (!sel_refresh(j)) sel_clear();
}

void tasks_open_detail(AgentSession* s, u32 id) {
    if (!s || !id) return;
    for (u32 i = 0; i < g_sessions.count; ++i) {
        const OpenSession* o = &g_sessions.open[i];
        if (o->s != s) continue;
        BgJobInfo rows[TASKS_BG_PER_SESS];
        const u32 n = sess_bg_list(s, rows, TASKS_BG_PER_SESS, nullptr);
        for (u32 k = 0; k < n; ++k)
            if (rows[k].id == id) {
                sel_set(o, &rows[k]);
                return;
            }
        return;
    }
}

// ---- formatting & visuals ------------------------------------------------------------------------------

static u64 safe_elapsed(const BgJobInfo* j) {
    const u64 end = j->end_ms ? j->end_ms : tr_now_ms();
    return end > j->start_ms && j->start_ms ? end - j->start_ms : 0;
}

// "1 min 5 s" while running or once stopped (the dot says which), "exit 0 · 3 s" once it exited.
static void row_status(const BgJobInfo* j, char* out, u32 cap) {
    char dur[48];
    bg_fmt_duration(safe_elapsed(j), dur, sizeof(dur));
    if (j->state == BGJ_RUNNING || j->state == BGJ_KILLED) str_copy(out, cap, dur);
    else snprintf(out, cap, "exit %d \xC2\xB7 %s", j->exit_code, dur);
}

// A subagent row's right-hand text: just the time when the dot / check already says the state.
static const char* sub_status(const SubItem* it) {
    if (it->kind == SUBK_TASK) return it->quiet_state ? it->elapsed : it->status;
    return it->badge == BADGE_RUNNING ? "" : it->status;
}

static ImU32 state_color(const BgJobInfo* j) {
    if (j->state == BGJ_RUNNING) return col32(g_pal.primary);
    if (j->state == BGJ_KILLED) return col32(g_pal.on_surface_variant);
    return col32(j->exit_code == 0 ? g_pal.ok : g_pal.error);
}

static void state_dot(ImDrawList* dl, ImVec2 c, f32 r, const BgJobInfo* j) {
    if (j->state == BGJ_RUNNING) sessui_draw_dot(dl, c, r, BADGE_RUNNING);
    else if (j->state == BGJ_KILLED) dl->AddCircle(c, r, state_color(j), 12, 1.2f);
    else dl->AddCircleFilled(c, r, state_color(j), 12);
}

static void time_of_day(u64 unix_ms, char* out, u32 cap) {
    const time_t t = (time_t)(unix_ms / 1000);
    struct tm lt;
    if (localtime_s(&lt, &t) == 0) strftime(out, cap, "%H:%M:%S", &lt);
    else str_copy(out, cap, "?");
}

// ---- dropdown list rows --------------------------------------------------------------------------------

// "3 running · 4 finished", "3 running" or "4 finished": the same wording in the dropdown title and each section.
static void fmt_counts(char* out, u32 cap, u32 running, u32 total) {
    const u32 finished = total > running ? total - running : 0;
    if (running && finished) snprintf(out, cap, "%u running \xC2\xB7 %u finished", running, finished);
    else if (running) snprintf(out, cap, "%u running", running);
    else if (finished) snprintf(out, cap, "%u finished", finished);
    else out[0] = 0;
}

// `show_count` is false when this is the only section: its count would repeat the dropdown title.
static void section_header(const char* icon, const char* title, u32 running, u32 total, bool show_count, f32 fs, f32 rh) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, right = a.x + w;
    const f32 small = px(fs * 0.84f), cy = a.y + rh * 0.5f, ty = a.y + px((rh - small) * 0.5f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    f32 x = a.x + px(fs * 0.25f);
    ui_icon(dl, ImVec2(x + px(small * 0.45f), cy), icon, px(small * 0.9f), dim);
    x += px(small * 1.35f);
    dl->AddText(g_fonts.bold, small, ImVec2(x, ty), dim, title);
    char count[64];
    fmt_counts(count, sizeof(count), running, total);
    if (show_count && count[0]) {
        const f32 cw = text_width(g_fonts.regular, small, count, nullptr);
        dl->AddText(g_fonts.regular, small, ImVec2(right - cw - px(fs * 0.25f), ty), dim, count);
    }
    ImGui::Dummy(ImVec2(w > 1 ? w : 1, rh));
}

// Offset of a label `over` px wider than its slot while its row `key` is hovered: hold, glide to the end, hold,
// glide back. 0 for every other row.
static f32 marquee_offset(u32 key, bool hovered, f32 over) {
    static u32 s_key;
    static f64 s_t0;
    if (!hovered || over <= 0.0f) {
        if (s_key == key) s_key = 0;
        return 0.0f;
    }
    const f64 now = timer_now();
    if (s_key != key) {
        s_key = key;
        s_t0 = now;
    }
    app_wake_in(1.0 / 60.0);
    const f64 hold = 0.8, speed = 60.0 * theme_scale(), glide = over / speed;
    f64 t = fmod(now - s_t0, 2.0 * (hold + glide));
    if (t < hold) return 0.0f;
    t -= hold;
    if (t < glide) return (f32)(t * speed);
    t -= glide;
    if (t < hold) return over;
    t -= hold;
    return over - (f32)(t * speed);
}

// Draws `main` in primary text, and when items span multiple chats appends a dim " · <chat>" suffix inside the clip.
// A label too wide for its slot scrolls horizontally while the row is hovered.
static void draw_row_label(ImDrawList* dl, ImFont* font, f32 size, f32 x, f32 y, f32 right, const char* main, const char* chat,
                           u32 key, bool hovered) {
    char tag[144] = "";
    if (s_chat_sources > 1 && chat && chat[0]) snprintf(tag, sizeof(tag), "  \xC2\xB7  %s", chat);
    const f32 mw = text_width(font, size, main, nullptr);
    const f32 total = mw + (tag[0] ? text_width(g_fonts.regular, size, tag, nullptr) : 0.0f);
    const f32 lx = x - px(marquee_offset(key, hovered, total - (right - x)));
    dl->PushClipRect(ImVec2(x, y - size * 0.4f), ImVec2(right > x ? right : x, y + size * 1.5f), true);
    dl->AddText(font, size, ImVec2(lx, y), col32(g_pal.on_surface), main);
    if (tag[0]) dl->AddText(g_fonts.regular, size, ImVec2(lx + mw, y), col32(g_pal.on_surface_variant, 0.78f), tag);
    dl->PopClipRect();
}

static bool task_row(const CmdEntry* e, u32 idx, bool selected, f32 fs, f32 rh) {
    AgentSession* s = g_sessions.open[e->open].s;
    const BgJobInfo* j = &e->job;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, right = a.x + w, small = px(fs * 0.86f);
    ImGui::PushID((int)(idx + 0x1000));
    if (selected) dl->AddRectFilled(a, ImVec2(right, a.y + rh), col32(g_pal.primary_container), px(fs * 0.2f));
    const f32 x = a.x + px(fs * 0.7f);
    state_dot(dl, ImVec2(x + px(small * 0.45f), a.y + rh * 0.5f), px(small * 0.23f), j);
    f32 bx = right - px(fs * 0.3f);
    if (j->state == BGJ_RUNNING && !j->external) {
        bx = right - rh;
        ImGui::SetCursorScreenPos(ImVec2(bx, a.y));
        if (ui_icon_button("##stop", ICON_STOP, "Stop this task (ends its whole process tree)", rh)) sess_bg_stop(s, j->id);
    }
    char status[96];
    row_status(j, status, sizeof(status));
    const f32 sx = bx - text_width(g_fonts.regular, small, status, nullptr) - px(fs * 0.5f);
    const f32 ty = a.y + px((rh - small) * 0.5f);
    dl->AddText(g_fonts.regular, small, ImVec2(sx, ty), col32(g_pal.on_surface_variant), status);
    ImGui::SetCursorScreenPos(a);
    const bool click = ImGui::InvisibleButton("##row", ImVec2(sx - a.x > 1 ? sx - a.x : 1, rh));
    const bool hov = ImGui::IsItemHovered();
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (!selected) ui_hot_rect(dl, a, ImVec2(sx, a.y + rh));
    }
    const f32 tx = x + px(small * 1.4f);
    draw_row_label(dl, j->description[0] ? g_fonts.regular : g_fonts.mono, small, tx, ty, sx - px(fs * 0.3f),
                   j->description[0] ? j->description : j->command, e->chat, idx + 0x1000, hov);
    if (hov && ui_begin_tooltip()) {
        ImGui::PushTextWrapPos(px(fs * 36.0f));
        ImGui::TextUnformatted(j->command);
        ImGui::TextDisabled("%s", j->state == BGJ_RUNNING ? "Running" : j->state == BGJ_KILLED ? "Stopped" : "Exited");
        ImGui::TextDisabled("Chat: %s", e->chat);
        ImGui::TextDisabled("Click for the full command and its output");
        ImGui::PopTextWrapPos();
        ui_end_tooltip();
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, rh));
    return click;
}

static bool sub_row(const SubEntry* e, u32 id_base, u32 k, f32 fs, f32 rh) {
    const SubItem* it = &e->item;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x, right = a.x + w, small = px(fs * 0.86f);
    ImGui::PushID((int)(id_base + k));
    const bool click = ImGui::InvisibleButton("##sub", ImVec2(w > 1 ? w : 1, rh));
    const bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    if (hov) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ui_hot_rect(dl, a, ImVec2(right, a.y + rh));
    }
    const f32 x = a.x + px(fs * 0.7f), cy = a.y + rh * 0.5f, ty = a.y + px((rh - small) * 0.5f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    if (it->badge != BADGE_NONE) sessui_draw_dot(dl, ImVec2(x + px(small * 0.45f), cy), px(small * 0.23f), it->badge);
    else ui_icon(dl, ImVec2(x + px(small * 0.45f), cy), ICON_CHECK, px(small * 0.8f), dim);
    const char* status = sub_status(it);
    const f32 sx = right - px(fs * 0.3f) - text_width(g_fonts.regular, small, status, nullptr);
    dl->AddText(g_fonts.regular, small, ImVec2(sx, ty), it->failed ? col32(g_pal.error) : dim, status);
    const f32 tx = x + px(small * 1.4f);
    const f32 title_right = sx - px(fs * 0.3f);
    draw_row_label(dl, g_fonts.regular, small, tx, ty, title_right, it->title, e->chat, id_base + k, hov);
    if (hov) {
        const char* hint = it->kind == SUBK_TASK ? "Click to see this subagent's conversation" : "Click to open this chat";
        ui_tooltip("%s \xE2\x80\x94 %s\nChat: %s\n%s", it->title, it->status, e->chat, hint);
    }
    return click;
}

// ---- header button & dropdown --------------------------------------------------------------------------

f32 tasks_header_draw(f32 right_x, f32 th, ImRect* out_rect) {
    collect();
    if (s_running) app_wake_in(1.0);        // keep running indicator pulsing & timers ticking

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 small = px(fs * 0.88f);
    const bool active_win = app_window_active();

    if (!s_total) {
        s_dd_open = false;
        if (out_rect) *out_rect = ImRect(0, 0, 0, 0);
        const char* idle = "No running tasks";
        const f32 lw = text_width(g_fonts.regular, small, idle, nullptr);
        const f32 tx = px(right_x - S(12.0f) - lw);
        const f32 ty = px((th - small) * 0.5f) - 1.0f;
        dl->AddText(g_fonts.regular, small, ImVec2(tx, ty), col32(g_pal.on_surface_variant, active_win ? 1.0f : 0.5f), idle);
        return tx - S(6.0f);
    }

    char label[64];
    if (s_running) snprintf(label, sizeof(label), "%u running task%s", s_running, s_running == 1 ? "" : "s");
    else snprintf(label, sizeof(label), "%u finished task%s", s_total, s_total == 1 ? "" : "s");

    ImFont* font = s_running ? g_fonts.bold : g_fonts.regular;
    const f32 lw = text_width(font, small, label, nullptr);
    const f32 pad_x = S(6.0f), dot_r = px(small * 0.22f), dot_gap = S(7.0f), chev_w = px(small * 0.65f);
    const f32 lead_w = s_running ? dot_r * 2.0f + dot_gap : 0.0f;
    const f32 bw = px(pad_x + lead_w + lw + S(5.0f) + chev_w + pad_x);
    const ImRect r(right_x - S(6.0f) - bw, 0.0f, right_x - S(6.0f), th);
    if (out_rect) *out_rect = r;

    ImGui::SetCursorScreenPos(r.Min);
    const bool was_open = s_dd_open;
    const bool clicked = ImGui::InvisibleButton("##header_tasks", r.GetSize(), ImGuiButtonFlags_PressedOnClick);
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool open = ImGui::IsPopupOpen("##tasks_dropdown");
    if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);

    // No box or pill: text + chevron light up on hover / open, matching the title-bar menus.
    const bool lit = hov || open || held;
    const ImVec4 fg = s_running ? (lit ? g_pal.primary : g_pal.on_surface)
                                : (held ? g_pal.primary : lit ? g_pal.on_surface : g_pal.on_surface_variant);
    const f32 fg_a = lit || active_win ? 1.0f : (s_running ? 0.65f : 0.5f);
    const ImU32 ink = col32(fg, fg_a);

    const f32 cy = th * 0.5f;
    if (s_running) sessui_draw_dot(dl, ImVec2(r.Min.x + pad_x + dot_r, cy), dot_r, BADGE_RUNNING);

    const f32 tx = r.Min.x + pad_x + lead_w;
    const f32 ty = px((th - small) * 0.5f) - 1.0f;
    dl->AddText(font, small, ImVec2(tx, ty), ink, label);
    ui_icon(dl, ImVec2(r.Max.x - pad_x - chev_w * 0.5f, cy), open ? ICON_CHEVRON_UP : ICON_CHEVRON_DOWN, chev_w, ink);

    if (hov && !open) {
        const u32 finished = s_total > s_running ? s_total - s_running : 0;
        if (s_running && finished) ui_tooltip("%u running \xC2\xB7 %u finished \xE2\x80\x94 click to inspect", s_running, finished);
        else if (s_running) ui_tooltip("%u running across open chats \xE2\x80\x94 click to inspect", s_running);
        else ui_tooltip("%u finished task%s \xE2\x80\x94 click to view", s_total, s_total == 1 ? "" : "s");
    }

    if (clicked && !was_open) ImGui::OpenPopup("##tasks_dropdown");

    // Dropdown anchored to the right edge of the header button, just below the title bar.
    const ImVec2 vp = ImGui::GetMainViewport()->WorkSize;
    f32 dd_w = px(fs * 28.0f);
    if (dd_w > vp.x - S(24.0f)) dd_w = vp.x - S(24.0f);
    if (dd_w < S(240.0f)) dd_w = S(240.0f);
    ImGui::SetNextWindowPos(ImVec2(r.Max.x, th + S(2.0f)), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(dd_w, 0.0f), ImVec2(dd_w, px(vp.y * 0.65f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(10.0f), S(8.0f)));
    s_dd_open = false;
    if (ImGui::BeginPopup("##tasks_dropdown", ImGuiWindowFlags_AlwaysAutoResize)) {
        s_dd_open = true;
        const f32 rh = px(ImGui::GetFrameHeight()), group_gap = px(fs * 0.4f);
        ImGui::PushFont(g_fonts.bold, 0.0f);
        ImGui::TextUnformatted("Tasks");
        ImGui::PopFont();
        char summary[64];
        fmt_counts(summary, sizeof(summary), s_running, s_total);
        if (summary[0]) {
            const f32 sw = ImGui::CalcTextSize(summary).x;
            ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - sw);
            ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
            ImGui::TextUnformatted(summary);
            ImGui::PopStyleColor();
        }
        ImGui::Separator();

        const OpenSession* open_task_sess = nullptr;
        BgJobInfo open_task_job = {};
        bool have_open_sub = false;
        u32 open_sub_session = 0;
        SubItem open_sub_item = {};
        bool close_dd = false;

        const u32 sections = (s_cmd_count > 0 ? 1u : 0u) + (s_subagent_count > 0 ? 1u : 0u) + (s_chat_sub_count > 0 ? 1u : 0u);
        const f32 content_h = rh * (f32)(sections + s_total) + (sections > 1 ? group_gap * (f32)(sections - 1) : 0.0f);
        const f32 max_list = px(vp.y * 0.52f);
        const f32 list_h = content_h > max_list ? max_list : content_h;
        if (ImGui::BeginChild("##tasks_dd_list", ImVec2(0.0f, list_h > rh ? list_h : rh), ImGuiChildFlags_None)) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
            bool any_drawn = false;
            if (s_cmd_count) {
                section_header(ICON_TERMINAL, "Commands", s_cmd_running, s_cmd_count, sections > 1, fs, rh);
                for (u32 k = 0; k < s_cmd_count; ++k) {
                    const OpenSession* o = &g_sessions.open[s_cmds[k].open];
                    const bool selected = s_sel.open && s_sel.s == o->s && s_sel.id == s_cmds[k].job.id;
                    if (task_row(&s_cmds[k], k, selected, fs, rh)) {
                        open_task_sess = o;
                        open_task_job = s_cmds[k].job;
                        close_dd = true;
                    }
                }
                any_drawn = true;
            }
            if (s_subagent_count) {
                if (any_drawn) ImGui::Dummy(ImVec2(0, group_gap));
                section_header(ICON_PEOPLE, "Subagents", s_subagent_running, s_subagent_count, sections > 1, fs, rh);
                for (u32 k = 0; k < s_subagent_count; ++k) {
                    if (sub_row(&s_subagents[k], 0x10000, k, fs, rh)) {
                        have_open_sub = true;
                        open_sub_session = s_subagents[k].open;
                        open_sub_item = s_subagents[k].item;
                        close_dd = true;
                    }
                }
                any_drawn = true;
            }
            if (s_chat_sub_count) {
                if (any_drawn) ImGui::Dummy(ImVec2(0, group_gap));
                section_header(ICON_CHAT, "Agent chats", s_chat_sub_running, s_chat_sub_count, sections > 1, fs, rh);
                for (u32 k = 0; k < s_chat_sub_count; ++k) {
                    if (sub_row(&s_agent_chats[k], 0x20000, k, fs, rh)) {
                        have_open_sub = true;
                        open_sub_session = s_agent_chats[k].open;
                        open_sub_item = s_agent_chats[k].item;
                        close_dd = true;
                    }
                }
            }
            ImGui::PopStyleVar();
        }
        ImGui::EndChild();
        if (close_dd) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();

        if (open_task_sess) {
            sel_set(open_task_sess, &open_task_job);
        } else if (have_open_sub) {
            subs_open(open_sub_session, &open_sub_item);
        }
    }
    ImGui::PopStyleVar();
    return r.Min.x;
}

// ---- floating task detail dialog -----------------------------------------------------------------------

static void mono_field(const char* id, Vec<char>* text, f32 max_lines) {
    if (!text->data) buf_append(text, "", 0);
    if (!text->data) return;
    ImGui::PushFont(g_fonts.mono, 0.0f);
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 wrap_w = ImGui::GetContentRegionAvail().x - st.FramePadding.x * 2 - st.ScrollbarSize;
    const f32 line = ImGui::GetTextLineHeight();
    const f32 text_h = ImGui::CalcTextSize(text->data, text->data + text->count, false, wrap_w > 1 ? wrap_w : 1).y;
    const f32 h = (text_h < line * max_lines ? (text_h > line ? text_h : line) : line * max_lines) + st.FramePadding.y * 2 + 2;
    ImGui::InputTextMultiline(id, text->data, text->count + 1, ImVec2(-1, h), ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    ImGui::PopFont();
}

static void detail_header(f32 fs) {
    const BgJobInfo* j = &s_sel.info;
    char dur[48], started[16], line[200];
    bg_fmt_duration(safe_elapsed(j), dur, sizeof(dur));
    time_of_day(j->start_ms, started, sizeof(started));
    if (j->state == BGJ_RUNNING) snprintf(line, sizeof(line), "Running for %s (started %s)", dur, started);
    else if (j->state == BGJ_KILLED) snprintf(line, sizeof(line), "%s after %s (started %s)", j->by_user ? "Stopped by you" : "Stopped by the agent", dur, started);
    else snprintf(line, sizeof(line), "Exited with code %d after %s (started %s)", j->exit_code, dur, started);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const f32 r = px(fs * 0.22f);
    state_dot(ImGui::GetWindowDrawList(), ImVec2(p.x + r, p.y + ImGui::GetTextLineHeight() * 0.5f), r, j);
    ImGui::SetCursorScreenPos(ImVec2(p.x + r * 2 + px(fs * 0.45f), p.y));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(state_color(j)));
    ImGui::TextUnformatted(line);
    ImGui::PopStyleColor();
    if (j->state == BGJ_RUNNING && !j->external) {
        ImGui::SameLine();
        if (ui_button(ICON_STOP " Stop", UI_BTN_DANGER)) sess_bg_stop(s_sel.s, j->id);
    }
    if (j->description[0]) {
        ImGui::PushFont(g_fonts.bold, 0.0f);
        ImGui::TextWrapped("%s", j->description);
        ImGui::PopFont();
    }
}

APP_HOOK(tasks_detail_dialog, HOOK_FRAME) {
    if (!s_sel.open || !s_sel.s) return;
    const BgJobInfo* cur = sel_find();
    if (!cur || !sel_refresh(cur)) {
        sel_clear();
        return;
    }
    if (s_sel.info.state == BGJ_RUNNING) app_wake_in(DETAIL_REFRESH_S);
    const f32 fs = ImGui::GetFontSize();
    char title[160];
    if (s_sel.info.description[0]) snprintf(title, sizeof(title), "%.96s###task_detail", s_sel.info.description);
    else snprintf(title, sizeof(title), "Background task %u###task_detail", s_sel.id);
    ui_next_window_size(46.0f, 34.0f);
    if (ui_begin_dialog(title, &s_sel.open)) {
        detail_header(fs);
        ImGui::Spacing();
        ImGui::TextDisabled("Command");
        mono_field("##cmd", &s_sel.command, 6.0f);
        if (s_sel.cwd.count && s_sel.cwd.data && s_sel.cwd.data[0]) {
            ImGui::TextDisabled("Folder");
            ImGui::SameLine();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(s_sel.cwd.data);
            ImGui::PopTextWrapPos();
        }
        ImGui::Spacing();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Output");
        ImGui::SameLine();
        if (ui_button(ICON_COPY " Copy", UI_BTN_TEXT)) ImGui::SetClipboardText(s_sel.output.data ? s_sel.output.data : "");
        if (ImGui::IsItemHovered()) ui_tooltip("Copy the output shown below");
        if (s_sel.info.out_bytes > BGJOB_LOG_CAP) {
            ImGui::SameLine();
            ImGui::TextDisabled("(earlier output dropped: the last part is kept)");
        }
        ImGui::PushStyleColor(ImGuiCol_ChildBg, g_pal.container);
        const bool vis = ImGui::BeginChild("##task_out", ImVec2(-1, -1), ImGuiChildFlags_AlwaysUseWindowPadding,
                                           ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::PopStyleColor();
        if (vis) {
            ImGui::PushFont(g_fonts.mono, 0.0f);
            const char* o = s_sel.output.data;
            if (o && s_sel.output.count && o[0]) ImGui::TextUnformatted(o);
            else ImGui::TextDisabled(s_sel.info.state == BGJ_RUNNING ? "(no output yet)" : "(no output)");
            ImGui::PopFont();
            const f32 y = ImGui::GetScrollY(), max_y = ImGui::GetScrollMaxY(), eps = px(fs * 0.7f);
            if (s_sel.stick && y < s_sel.prev_max - eps) s_sel.stick = false;
            if (y >= max_y - eps) s_sel.stick = true;
            if (s_sel.stick) ImGui::SetScrollY(max_y);
            s_sel.prev_max = max_y;
        }
        ImGui::EndChild();
    }
    ImGui::End();
    if (!s_sel.open) sel_clear();
}
