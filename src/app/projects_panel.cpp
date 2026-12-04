// The "Projects" panel (app/projects_panel.h): search box + Add project, the pinned Chats group (project-less
// chats, project/chats.h), then the projects (last used first), each a fold with its sessions. Rows are drawn with
// the draw list over invisible buttons, like the chat rows.
#include "app/projects_panel.h"
#include "app/md_flow.h"
#include "app/notify.h"
#include "app/panel.h"
#include "app/session_ui.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "app/theme.h"
#include "core/str.h"
#include "imgui_internal.h"
#include <stdio.h>
#include <string.h>

static char s_query[128];
static Vec<char> s_open_ids;            // expanded projects: NUL-separated ids
static bool s_first_frame = true;
static u32 s_seen_sessions = ~0u;       // g_sessions.count last frame (new / closed sessions refresh the lists)
static char s_menu_project[PROJECT_ID_LEN];
static SessionHeader s_menu_session;
static bool s_open_prj_menu, s_open_sess_menu;     // OpenPopup after the rows (same ID scope as BeginPopup)

// ---- expand state --------------------------------------------------------------------------------------

static i32 find_open(const char* id) {
    for (u32 i = 0; i < s_open_ids.count;) {
        const char* e = s_open_ids.data + i;
        if (!strcmp(e, id)) return (i32)i;
        i += (u32)strlen(e) + 1;
    }
    return -1;
}

static bool is_expanded(const char* id) { return find_open(id) >= 0; }

static void set_expanded(const char* id, bool open) {
    const i32 at = find_open(id);
    if (open && at < 0) vec_append(&s_open_ids, id, (u32)strlen(id) + 1);
    if (!open && at >= 0) {
        const u32 n = (u32)strlen(id) + 1;
        memmove(s_open_ids.data + at, s_open_ids.data + at + n, s_open_ids.count - (u32)at - n);
        s_open_ids.count -= n;
    }
}

// ---- row drawing ---------------------------------------------------------------------------------------

static void text_clip(ImDrawList* dl, ImFont* f, f32 size, ImVec2 at, ImU32 col, const char* s, f32 max_x) {
    const f32 w = text_width(f, size, s, nullptr);
    if (at.x + w <= max_x) {
        dl->AddText(f, size, at, col, s);
        return;
    }
    const f32 ell = text_width(f, size, "\xE2\x80\xA6", nullptr);
    ImFontBaked* bk = f->GetFontBaked(size);
    const char* p = s;
    const char* end = s + strlen(s);
    f32 acc = 0.0f;
    while (p < end) {
        unsigned c;
        int k = ImTextCharFromUtf8(&c, p, end);
        if (k < 1) k = 1;
        const f32 adv = bk->GetCharAdvance((ImWchar)c);
        if (at.x + acc + adv > max_x - ell) break;
        acc += adv;
        p += k;
    }
    dl->AddText(f, size, at, col, s, p);
    dl->AddText(f, size, ImVec2(at.x + acc, at.y), col, "\xE2\x80\xA6");
}

// Small "+" glyph button at `c` (hover circle). Returns true when clicked.
static bool plus_button(const char* id, ImVec2 c, f32 r, const char* tip) {
    ImGui::SetCursorScreenPos(ImVec2(c.x - r, c.y - r));
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(r * 2, r * 2));
    const bool hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddCircleFilled(c, r, col32(g_pal.on_surface, 0.1f), 16);
    const f32 k = r * 0.5f;
    const ImU32 col = col32(hov ? g_pal.on_surface : g_pal.on_surface_variant);
    dl->AddLine(ImVec2(c.x - k, c.y), ImVec2(c.x + k, c.y), col, 1.4f);
    dl->AddLine(ImVec2(c.x, c.y - k), ImVec2(c.x, c.y + k), col, 1.4f);
    if (tip) ImGui::SetItemTooltip("%s", tip);
    return clicked;
}

// Header row of a project or of the Chats group (p = null). Returns true when clicked (toggles the fold).
static bool group_row(const char* id, const char* name, const Project* p, bool expanded, u32 session_count) {
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight() + 2);
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool chats = !p;
    ImGui::PushID(id);
    ImGui::SetNextItemAllowOverlap();
    const bool clicked = ImGui::InvisibleButton("##prj", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        str_copy(s_menu_project, sizeof(s_menu_project), id);
        s_open_prj_menu = true;
    }
    if (hov && chats) ImGui::SetItemTooltip("Conversations without a project folder. Each chat works in its own private scratch folder.");
    if (hov && p && p->root_count) {
        if (ImGui::BeginItemTooltip()) {
            for (u32 i = 0; i < p->root_count; ++i) ImGui::TextUnformatted(p->roots[i]);
            ImGui::EndTooltip();
        }
    }
    if (hov) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), col32(g_pal.on_surface, 0.05f), px(fs * 0.3f));
    const ImU32 dim = col32(g_pal.on_surface_variant);
    ImGui::RenderArrow(dl, ImVec2(a.x + px(fs * 0.2f), a.y + px((h - fs * 0.8f) * 0.5f)), dim, expanded ? ImGuiDir_Down : ImGuiDir_Right, 0.7f);
    const f32 tx = a.x + px(fs * 1.2f);
    const f32 right = a.x + w - (hov ? h : px(fs * 0.4f));
    char count[16];
    snprintf(count, sizeof(count), "%u", session_count);
    const f32 cw = session_count ? text_width(g_fonts.regular, fs * 0.86f, count, nullptr) : 0.0f;
    text_clip(dl, g_fonts.bold, fs, ImVec2(tx, a.y + px((h - fs) * 0.5f)), col32(g_pal.on_surface), name, right - cw - px(fs * 0.6f));
    if (session_count && !hov) dl->AddText(g_fonts.regular, px(fs * 0.86f), ImVec2(right - cw, a.y + px((h - fs * 0.86f) * 0.5f)), dim, count);
    if (hov) {
        if (plus_button("##new", ImVec2(a.x + w - h * 0.5f, a.y + h * 0.5f), h * 0.36f, chats ? "New chat (Ctrl+N)" : "New session") &&
            !state_new_session(id))
            sessui_flash(chats ? "Couldn't create the chat." : "Couldn't create the session.", true);
    }
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h + st.ItemSpacing.y * 0.25f));
    ImGui::PopID();
    return clicked;
}

static void session_row(const char* project_id, const SessionHeader* hdr, u64 now) {
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const i32 open = sessui_find_open(project_id, hdr->id);
    const bool active = open >= 0 && open == g_sessions.active;
    char title[256];
    str_copy(title, sizeof(title), hdr->title);
    u8 badge = BADGE_NONE;
    bool attention = false;
    if (open >= 0) {
        AgentSession* s = g_sessions.open[open].s;
        sess_lock_read(s);
        if (const SessionHeader* live = sess_header(s)) str_copy(title, sizeof(title), live->title);
        const SessStatus* ss = sess_status(s);
        badge = ss ? sessui_badge_of(ss->state) : (u8)BADGE_NONE;
        sess_unlock_read(s);
        attention = notify_attention(s);
    }
    ImGui::PushID(hdr->id);
    if (ImGui::InvisibleButton("##sess", ImVec2(w, h))) state_open_session(project_id, hdr->id);
    const bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        str_copy(s_menu_project, sizeof(s_menu_project), project_id);
        s_menu_session = *hdr;
        str_copy(s_menu_session.title, sizeof(s_menu_session.title), title);
        s_open_sess_menu = true;
    }
    if (hov && badge != BADGE_NONE) ImGui::SetItemTooltip("%s", sessui_badge_label(badge));
    const f32 round = px(fs * 0.3f);
    if (active) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), col32(g_pal.primary_container), round);
    else if (hov) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), col32(g_pal.on_surface, 0.05f), round);
    const f32 indent = px(fs * 1.2f);
    if (open >= 0) sessui_draw_dot(dl, ImVec2(a.x + indent * 0.55f, a.y + h * 0.5f), px(fs * 0.22f), badge);
    char when[32];
    sui_relative_time(now, hdr->mtime_ms ? hdr->mtime_ms : hdr->created_ms, when, sizeof(when));
    const f32 sf = px(fs * 0.86f);
    const f32 ww = text_width(g_fonts.regular, sf, when, nullptr);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    dl->AddText(g_fonts.regular, sf, ImVec2(a.x + w - ww - px(fs * 0.4f), a.y + px((h - sf) * 0.5f)), dim, when);
    const bool untitled = !title[0];
    const ImU32 tc = attention ? col32(g_pal.primary) : untitled ? dim : col32(g_pal.on_surface);
    text_clip(dl, attention ? g_fonts.bold : g_fonts.regular, fs, ImVec2(a.x + indent, a.y + px((h - fs) * 0.5f)), tc, untitled ? "Untitled" : title,
              a.x + w - ww - px(fs * 1.0f));
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h + st.ItemSpacing.y * 0.15f));
    ImGui::PopID();
}

// A dim action row under a group header ("+ New chat", "Show 12 more"): `plus` draws a "+" in the badge column.
static bool action_row(const char* id, const char* label, bool plus) {
    const ImGuiStyle& st = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 fs = ImGui::GetFontSize();
    const f32 h = px(ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const f32 w = ImGui::GetContentRegionAvail().x;
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    if (hov) dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), col32(g_pal.on_surface, 0.05f), px(fs * 0.3f));
    const f32 indent = px(fs * 1.2f);
    const ImU32 col = col32(hov ? g_pal.on_surface : g_pal.on_surface_variant);
    if (plus) {
        const ImVec2 c(a.x + indent * 0.55f, a.y + h * 0.5f);
        const f32 k = px(fs * 0.3f);
        dl->AddLine(ImVec2(c.x - k, c.y), ImVec2(c.x + k, c.y), col, 1.4f);
        dl->AddLine(ImVec2(c.x, c.y - k), ImVec2(c.x, c.y + k), col, 1.4f);
    }
    dl->AddText(g_fonts.regular, fs, ImVec2(a.x + indent, a.y + px((h - fs) * 0.5f)), col, label);
    ImGui::SetCursorScreenPos(a);
    ImGui::Dummy(ImVec2(w, h + st.ItemSpacing.y * 0.15f));
    return clicked;
}

// ---- panel ---------------------------------------------------------------------------------------------

static void empty_state() {
    const f32 fs = ImGui::GetFontSize();
    const f32 w = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(0, px(fs * 1)));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
    ImGui::TextUnformatted("No projects yet. A project is a folder the agent works in; its sessions are listed here.");
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, px(fs * 0.5f)));
    if (ImGui::Button("Add a project folder\xE2\x80\xA6", ImVec2(w, px(ImGui::GetFrameHeight() * 1.6f)))) prj_pick_start();
}

// Projects by last use, newest first.
static u32 sorted_projects(u32* out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < g_projects.rows.count && n < cap; ++i) {
        u32 k = n++;
        const u64 t = g_projects.rows.data[i].last_used_ms;
        while (k > 0 && g_projects.rows.data[out[k - 1]].last_used_ms < t) {
            out[k] = out[k - 1];
            --k;
        }
        out[k] = i;
    }
    return n;
}

static constexpr u32 CHATS_FOLDED_MAX = 8;     // chats shown before "Show N more"
static bool s_chats_all;

static bool title_hit(const SessionHeader* h) { return sui_title_matches(h->title[0] ? h->title : "Untitled", s_query); }

// One group (the Chats group: p = null): header, then when expanded its sessions newest first. False when the
// search hides it.
static bool draw_group(const char* id, const char* name, const Project* p, u64 now) {
    const f32 fs = ImGui::GetFontSize();
    const bool chats = !p;
    const bool searching = s_query[0] != 0;
    const Vec<SessionHeader>* list = prj_sessions(id);
    const u32 count = list ? list->count : 0;
    const bool name_hit = searching && sui_title_matches(name, s_query);
    u32 hits = 0;
    if (searching && list)
        for (u32 i = 0; i < list->count; ++i) hits += title_hit(&list->data[i]);
    if (searching && !hits && !name_hit) return false;
    const bool expanded = searching || is_expanded(id);
    if (group_row(id, name, p, expanded, count) && !searching) set_expanded(id, !expanded);
    if (!expanded) return true;
    if (chats && !searching && action_row("##new_chat", "New chat", true) && !state_new_chat()) sessui_flash("Couldn't create the chat.", true);
    u32 drawn = 0, hidden = 0;
    for (u32 i = 0; list && i < list->count; ++i) {
        const SessionHeader* h = &list->data[i];
        if (searching && !name_hit && !title_hit(h)) continue;
        // Folded Chats list: the newest few, plus an open / active chat further down.
        if (chats && !searching && !s_chats_all && drawn >= CHATS_FOLDED_MAX && sessui_find_open(id, h->id) < 0) {
            ++hidden;
            continue;
        }
        session_row(id, h, now);
        ++drawn;
    }
    char more[64];
    if (hidden) {
        snprintf(more, sizeof(more), "Show %u more", hidden);
        if (action_row("##more", more, false)) s_chats_all = true;
    } else if (chats && s_chats_all && !searching && count > CHATS_FOLDED_MAX && action_row("##less", "Show fewer", false)) {
        s_chats_all = false;
    }
    if (!count && !searching && !chats) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + px(fs * 1.2f));
        ImGui::TextDisabled("No sessions yet");
    }
    ImGui::Dummy(ImVec2(0, px(fs * 0.2f)));
    return true;
}

PANEL(draw_projects, "Projects", DOCK_LEFT) {
    if (g_sessions.count != s_seen_sessions) {
        prj_sessions_invalidate(nullptr);
        s_seen_sessions = g_sessions.count;
    }
    static const AgentSession* s_last_active;
    if (state_active_session() != s_last_active) {      // reveal the project of a newly active session
        s_last_active = state_active_session();
        if (s_last_active) set_expanded(g_sessions.open[g_sessions.active].project, true);
    }
    const f32 fs = ImGui::GetFontSize();
    const f32 bw = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - bw - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##search", "Search sessions", s_query, sizeof(s_query));
    ImGui::SameLine();
    const ImVec2 bp = ImGui::GetCursorScreenPos();
    if (plus_button("##add_project", ImVec2(bp.x + bw * 0.5f, bp.y + bw * 0.5f), bw * 0.45f, "Add a project folder\xE2\x80\xA6")) prj_pick_start();
    ImGui::SetCursorScreenPos(ImVec2(ImGui::GetWindowPos().x + ImGui::GetStyle().WindowPadding.x, bp.y + bw + ImGui::GetStyle().ItemSpacing.y));
    u32 order[256];
    const u32 n = sorted_projects(order, 256);
    if (s_first_frame) {
        set_expanded(CHATS_ID, true);
        if (n) set_expanded(g_projects.rows.data[order[0]].id, true);
        s_first_frame = false;
    }
    const u64 now = tr_now_ms();
    const bool searching = s_query[0] != 0;
    ImGui::BeginChild("##projects", ImVec2(0, 0), ImGuiChildFlags_None);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
    u32 shown = draw_group(CHATS_ID, CHATS_NAME, nullptr, now) ? 1 : 0;
    if (n && !searching) {      // pinned group, then a hairline before the projects
        const ImVec2 c = ImGui::GetCursorScreenPos();
        const f32 y = c.y + px(fs * 0.15f);
        ImGui::GetWindowDrawList()->AddLine(ImVec2(c.x, y), ImVec2(c.x + ImGui::GetContentRegionAvail().x, y), col32(g_pal.outline_variant));
        ImGui::Dummy(ImVec2(0, px(fs * 0.4f)));
    }
    for (u32 k = 0; k < n; ++k) {
        const Project* p = &g_projects.rows.data[order[k]];
        char pid[PROJECT_ID_LEN];
        str_copy(pid, sizeof(pid), p->id);
        shown += draw_group(pid, p->name[0] ? p->name : pid, p, now) ? 1 : 0;
    }
    ImGui::PopStyleVar();
    if (!n && !searching) empty_state();
    if (searching && !shown) ImGui::TextDisabled("No sessions match \xE2\x80\x9C%s\xE2\x80\x9D", s_query);
    if (s_open_prj_menu) ImGui::OpenPopup("##prj_menu");
    if (s_open_sess_menu) ImGui::OpenPopup("##sess_menu");
    s_open_prj_menu = s_open_sess_menu = false;
    if (ImGui::BeginPopup("##prj_menu")) {
        prj_project_menu(s_menu_project);
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##sess_menu")) {
        prj_session_menu(s_menu_project, &s_menu_session);
        ImGui::EndPopup();
    }
    ImGui::EndChild();
    prj_dialogs_draw();
}
