// Search all chats dialog (app/chat_search_ui.h).
#include "app/chat_search_ui.h"
#include "app/app.h"
#include "app/chat_find.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/session_ui_fmt.h"
#include "app/state.h"
#include "app/subagents.h"
#include "app/text_select.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "project/chats.h"
#include "project/session_index.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <windows.h>
#include <atomic>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

// Session folders are re-listed when the dialog opens and at most this often while typing (open sessions are
// always current: their docs follow every change).
constexpr u64 RELIST_MS = 1500;

struct SearchJob {
    u64 gen;
    char query[256];                // "" = only bring the index up to date (the dialog just opened)
    bool case_sensitive;
    bool whole_word;
    bool include_archived;
    bool relist;
    Vec<SessionProjectDesc> projects;
    Vec<SessionIndexOpenIn> open;   // every open session; .snap points into `snaps` when it changed
    Vec<SessionOpenSnap> snaps;
};

struct OpenKey {
    char project[20];
    char id[SESSION_ID_CAP];
    u64 key;
};

struct CollapsedKey {
    char project[20];
    char id[SESSION_ID_CAP];
};

enum RowKind : u8 { ROW_GROUP = 0, ROW_HIT = 1, ROW_MORE = 2 };

struct VisRow {
    u8 kind;        // RowKind
    u32 group;      // index in s_ui.res.groups
    u32 hit;        // index in s_ui.res.hits (ROW_HIT only)
    f32 y, h;
};

struct UiState {
    bool open;
    bool focus_win;
    bool focus_in;
    bool select_all;
    bool case_sensitive;
    bool whole_word;
    bool searching;
    bool scroll_to_sel;
    char buf[256];
    ImGuiID input_id;
    u64 active_gen;

    SessionSearchResult res;
    Vec<CollapsedKey> collapsed;
    Vec<VisRow> rows;
    f32 rows_total_h;
    i32 sel_row;    // index into `rows`, -1 when none
};

}  // namespace

static UiState s_ui = { false, false, false, false, false, false, false, false, {}, 0, 0, {}, {}, {}, 0.0f, -1 };

static SRWLOCK s_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_cv = CONDITION_VARIABLE_INIT;
static HANDLE s_thread;
static bool s_stop;
static std::atomic<u64> s_req_gen;
static SearchJob* s_pending_job;
static SessionSearchResult s_done_res;
static u64 s_done_gen;
static bool s_has_done;

static Vec<OpenKey> s_indexed_open;     // open-session docs the worker's index holds (under s_lock)

static void free_job(SearchJob* j) {
    if (!j) return;
    vec_free(&j->projects);
    vec_free(&j->open);
    for (u32 i = 0; i < j->snaps.count; ++i) session_open_snap_free(&j->snaps.data[i]);
    vec_free(&j->snaps);
    free(j);
}

static bool same_projects(const Vec<SessionProjectDesc>* a, const Vec<SessionProjectDesc>* b) {
    return a->count == b->count && (!a->count || !memcmp(a->data, b->data, a->count * sizeof(SessionProjectDesc)));
}

// The worker owns the search index: every job first brings it up to date (re-listing the session folders when due,
// rebuilding changed files in parallel), then searches it.
static DWORD WINAPI search_worker(void*) {
    SessionIndex ix = {};
    Vec<SessionProjectDesc> listed = {};
    u64 listed_ms = 0;
    Vec<ChatMatch> tmp = {};
    SessionSearchResult local_res = {};

    for (;;) {
        AcquireSRWLockExclusive(&s_lock);
        while (!s_pending_job && !s_stop)
            SleepConditionVariableSRW(&s_cv, &s_lock, INFINITE, 0);
        if (s_stop) {
            ReleaseSRWLockExclusive(&s_lock);
            break;
        }
        SearchJob* job = s_pending_job;
        s_pending_job = nullptr;
        ReleaseSRWLockExclusive(&s_lock);

        if (job->relist || GetTickCount64() - listed_ms >= RELIST_MS || !same_projects(&listed, &job->projects)) {
            session_index_refresh(&ix, job->projects.data, job->projects.count);
            listed.count = 0;
            vec_append(&listed, job->projects.data, job->projects.count);
            listed_ms = GetTickCount64();
        }
        session_index_set_open(&ix, job->open.data, job->open.count);
        AcquireSRWLockExclusive(&s_lock);
        s_indexed_open.count = 0;
        for (u32 i = 0; i < ix.open.count; ++i) {
            OpenKey k = {};
            str_copy(k.project, sizeof(k.project), ix.open.data[i].project);
            str_copy(k.id, sizeof(k.id), ix.open.data[i].id);
            k.key = ix.open.data[i].key;
            vec_push(&s_indexed_open, k);
        }
        ReleaseSRWLockExclusive(&s_lock);

        if (!job->query[0]) {
            free_job(job);
            continue;
        }

        SessionSearchOpts opts = {};
        opts.query = job->query;
        opts.query_len = (u32)strlen(job->query);
        opts.case_sensitive = job->case_sensitive;
        opts.whole_word = job->whole_word;
        opts.include_archived = job->include_archived;
        opts.cancel_gen = &s_req_gen;
        opts.expected_gen = job->gen;

        const bool ok = session_index_search(&ix, &opts, &tmp, &local_res);
        const u64 finished_gen = job->gen;
        free_job(job);

        if (ok && s_req_gen.load(std::memory_order_relaxed) == finished_gen) {
            AcquireSRWLockExclusive(&s_lock);
            if (s_req_gen.load(std::memory_order_relaxed) == finished_gen) {
                const SessionSearchResult t = s_done_res;
                s_done_res = local_res;
                local_res = t;
                session_search_result_clear(&local_res);
                s_done_gen = finished_gen;
                s_has_done = true;
            }
            ReleaseSRWLockExclusive(&s_lock);
            app_wake();
        }
    }

    session_search_result_free(&local_res);
    vec_free(&tmp);
    vec_free(&listed);
    session_index_free(&ix);
    return 0;
}

static bool ensure_worker() {
    if (s_thread) return true;
    s_stop = false;
    s_thread = CreateThread(nullptr, 0, search_worker, nullptr, 0, nullptr);
    return s_thread != nullptr;
}

// Queues a search of s_ui.buf. `relist`: the dialog opened, re-list the session folders (with an empty query this
// only warms the index up so the first keystroke is instant).
static void dispatch_scan(bool relist = false) {
    const u64 gen = s_req_gen.fetch_add(1, std::memory_order_relaxed) + 1;
    s_ui.active_gen = gen;

    if (!s_ui.buf[0]) {
        AcquireSRWLockExclusive(&s_lock);
        if (s_pending_job) relist |= s_pending_job->relist;
        free_job(s_pending_job);
        s_pending_job = nullptr;
        s_has_done = false;
        ReleaseSRWLockExclusive(&s_lock);
        session_search_result_clear(&s_ui.res);
        s_ui.rows.count = 0;
        s_ui.rows_total_h = 0.0f;
        s_ui.sel_row = -1;
        s_ui.searching = false;
        if (!relist) return;
    }

    if (!ensure_worker()) return;

    SearchJob* job = (SearchJob*)calloc(1, sizeof(SearchJob));
    if (!job) return;
    job->gen = gen;
    job->relist = relist;
    str_copy(job->query, sizeof(job->query), s_ui.buf);
    job->case_sensitive = s_ui.case_sensitive;
    job->whole_word = s_ui.whole_word;
    job->include_archived = g_config.search_archived;

    SessionProjectDesc chats_desc = {};
    str_copy(chats_desc.id, sizeof(chats_desc.id), CHATS_ID);
    str_copy(chats_desc.name, sizeof(chats_desc.name), CHATS_NAME);
    vec_push(&job->projects, chats_desc);
    for (u32 i = 0; i < g_projects.rows.count; ++i) {
        const Project& p = g_projects.rows.data[i];
        SessionProjectDesc d = {};
        str_copy(d.id, sizeof(d.id), p.id);
        str_copy(d.name, sizeof(d.name), p.name[0] ? p.name : p.id);
        vec_push(&job->projects, d);
    }

    // Open sessions: snapshot only those that changed since the worker last indexed them.
    Vec<OpenKey> indexed = {};
    AcquireSRWLockShared(&s_lock);
    vec_append(&indexed, s_indexed_open.data, s_indexed_open.count);
    ReleaseSRWLockShared(&s_lock);
    Vec<u32> snap_of = {};
    for (u32 i = 0; i < g_sessions.count; ++i) {
        const OpenSession* o = &g_sessions.open[i];
        if (!o->s) continue;
        SessionIndexOpenIn in = {};
        str_copy(in.project, sizeof(in.project), o->project);
        str_copy(in.id, sizeof(in.id), o->id);
        sess_lock_read(o->s);
        const SessionHeader* h = sess_header(o->s);
        const Transcript* tr = sess_transcript(o->s);
        const StreamAccum* live = sess_live(o->s);
        const SessStatus* st = sess_status(o->s);
        const bool running = st && (st->state == SS_STREAMING || st->state == SS_TOOLS || st->state == SS_RETRY_WAIT);
        in.key = session_open_key(h, tr, live, running, st ? st->tr_gen : 0);
        bool cached = false;
        for (u32 k = 0; k < indexed.count && !cached; ++k)
            cached = indexed.data[k].key == in.key && !strcmp(indexed.data[k].project, in.project) &&
                     !strcmp(indexed.data[k].id, in.id);
        u32 snap_idx = ~0u;
        if (!cached) {
            SessionOpenSnap snap;
            session_open_snap_capture(&snap, h, tr, live, running);
            str_copy(snap.header.project, sizeof(snap.header.project), o->project);
            str_copy(snap.header.id, sizeof(snap.header.id), o->id);
            if (vec_push(&job->snaps, snap)) snap_idx = job->snaps.count - 1;
            else session_open_snap_free(&snap);
        }
        sess_unlock_read(o->s);
        if (cached || snap_idx != ~0u) {
            vec_push(&job->open, in);
            vec_push(&snap_of, snap_idx);
        }
    }
    for (u32 i = 0; i < job->open.count && i < snap_of.count; ++i)
        if (snap_of.data[i] != ~0u) job->open.data[i].snap = &job->snaps.data[snap_of.data[i]];
    vec_free(&snap_of);
    vec_free(&indexed);

    s_ui.searching = job->query[0] != 0;
    AcquireSRWLockExclusive(&s_lock);
    if (s_pending_job) job->relist |= s_pending_job->relist;
    free_job(s_pending_job);
    s_pending_job = job;
    s_has_done = false;
    ReleaseSRWLockExclusive(&s_lock);
    WakeConditionVariable(&s_cv);
}

// ---- collapse & row building -----------------------------------------------------------------------------

static bool is_collapsed(const char* project, const char* id) {
    for (u32 i = 0; i < s_ui.collapsed.count; ++i)
        if (!strcmp(s_ui.collapsed.data[i].project, project) && !strcmp(s_ui.collapsed.data[i].id, id)) return true;
    return false;
}

static void toggle_collapsed(const char* project, const char* id) {
    for (u32 i = 0; i < s_ui.collapsed.count; ++i) {
        if (!strcmp(s_ui.collapsed.data[i].project, project) && !strcmp(s_ui.collapsed.data[i].id, id)) {
            s_ui.collapsed.data[i] = s_ui.collapsed.data[--s_ui.collapsed.count];
            return;
        }
    }
    CollapsedKey k = {};
    str_copy(k.project, sizeof(k.project), project);
    str_copy(k.id, sizeof(k.id), id);
    vec_push(&s_ui.collapsed, k);
}

static void rebuild_rows(f32 fs) {
    s_ui.rows.count = 0;
    const f32 group_h = px(fs * 2.05f);
    const f32 hit_h = px(fs * 1.82f);
    const f32 group_gap = px(fs * 0.4f);
    f32 y = 0.0f;

    for (u32 gi = 0; gi < s_ui.res.groups.count; ++gi) {
        if (gi > 0) y += group_gap;
        const SessionHitGroup& g = s_ui.res.groups.data[gi];
        VisRow gr = { ROW_GROUP, gi, 0, y, group_h };
        vec_push(&s_ui.rows, gr);
        y += group_h;

        if (is_collapsed(g.header.project, g.header.id)) continue;
        for (u32 k = 0; k < g.hit_count; ++k) {
            VisRow hr = { ROW_HIT, gi, g.first_hit + k, y, hit_h };
            vec_push(&s_ui.rows, hr);
            y += hit_h;
        }
        if (g.total_matches > g.hit_count) {
            VisRow mr = { ROW_MORE, gi, 0, y, hit_h };
            vec_push(&s_ui.rows, mr);
            y += hit_h;
        }
    }
    s_ui.rows_total_h = y;

    if (!s_ui.rows.count) {
        s_ui.sel_row = -1;
    } else if (s_ui.sel_row < 0 || (u32)s_ui.sel_row >= s_ui.rows.count) {
        // Prefer the first concrete match snippet row so Enter jumps straight to the top match.
        s_ui.sel_row = 0;
        for (u32 i = 0; i < s_ui.rows.count; ++i) {
            if (s_ui.rows.data[i].kind == ROW_HIT) {
                s_ui.sel_row = (i32)i;
                break;
            }
        }
    }
}

static void activate_row(u32 idx, bool background_tab) {
    if (idx >= s_ui.rows.count) return;
    const VisRow& r = s_ui.rows.data[idx];
    const SessionHitGroup& g = s_ui.res.groups.data[r.group];

    if (background_tab) {
        state_open_session(g.header.project, g.header.id, false);
        return;
    }

    const ChatMatch* target = nullptr;
    ChatMatch copy = {};
    if (r.kind == ROW_HIT && r.hit < s_ui.res.hits.count) {
        copy = s_ui.res.hits.data[r.hit].match;
        target = &copy;
    } else if (g.hit_count > 0 && g.first_hit < s_ui.res.hits.count) {
        copy = s_ui.res.hits.data[g.first_hit].match;
        target = &copy;
    }

    subview_close();
    if (!state_open_session(g.header.project, g.header.id, true)) return;
    chat_find_open_at(s_ui.buf, s_ui.case_sensitive, s_ui.whole_word, target);
    s_ui.open = false;
}

// ---- drawing helpers -------------------------------------------------------------------------------------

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

static void draw_highlight_span(ImDrawList* dl, ImFont* font, f32 size, ImVec2 text_pos, f32 max_x,
                                f32 row_y, f32 row_h, const char* s, u32 len, u32 hs, u32 he, bool active) {
    if (!s || hs >= he || hs >= len) return;
    if (he > len) he = len;
    ImFontBaked* bk = font->GetFontBaked(size);
    const f32 space = bk->GetCharAdvance(' ');
    const f32 hx0 = advance_to(bk, space, s, s + hs, text_pos.x);
    if (hx0 >= max_x) return;
    f32 hx1 = advance_to(bk, space, s, s + he, text_pos.x);
    if (hx1 > max_x) hx1 = max_x;
    if (hx1 <= hx0) return;

    const bool dk = theme_is_dark();
    const f32 pad_v = px((row_h - size * 1.38f) * 0.5f);
    const f32 y0 = pad_v > 1.0f ? row_y + pad_v : row_y + 1.0f;
    const f32 y1 = pad_v > 1.0f ? row_y + row_h - pad_v : row_y + row_h - 1.0f;
    dl->AddRectFilled(ImVec2(hx0, y0), ImVec2(hx1, y1),
                      col32(g_pal.warn, active ? (dk ? 0.42f : 0.34f) : (dk ? 0.24f : 0.20f)), 2.0f);
    if (active) dl->AddRect(ImVec2(hx0, y0), ImVec2(hx1, y1), col32(g_pal.warn, 0.90f), 2.0f);
}

static f32 draw_ellipsized(ImDrawList* dl, ImFont* font, f32 size, ImVec2 at, f32 max_x, ImU32 col, const char* s) {
    if (!s || !s[0] || at.x >= max_x) return at.x;
    const u32 n = (u32)strlen(s);
    const f32 full_w = text_width(font, size, s, s + n);
    if (at.x + full_w <= max_x) {
        dl->AddText(font, size, at, col, s, s + n);
        return at.x + full_w;
    }
    const f32 ell = text_width(font, size, "\xE2\x80\xA6", nullptr);
    if (max_x - at.x <= ell) return at.x;
    ImFontBaked* bk = font->GetFontBaked(size);
    const char* p = s;
    f32 acc = 0.0f;
    while (p < s + n) {
        unsigned c;
        int k = ImTextCharFromUtf8(&c, p, s + n);
        if (k < 1) k = 1;
        const f32 adv = bk->GetCharAdvance((ImWchar)c);
        if (acc + adv > max_x - at.x - ell) break;
        acc += adv;
        p += k;
    }
    dl->AddText(font, size, at, col, s, p);
    dl->AddText(font, size, ImVec2(at.x + acc, at.y), col, "\xE2\x80\xA6");
    return at.x + acc + ell;
}

static bool pill_toggle(const char* id, const char* label, bool active, const char* tip, f32 h) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 tw = ImGui::CalcTextSize(label).x;
    const f32 w = floorf(tw + st.FramePadding.x * 1.8f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    if (tip) ui_item_tooltip("%s", tip);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 b(p.x + w, p.y + h);
    if (active) {
        dl->AddRectFilled(p, b, col32(held ? theme_pressed(g_pal.primary_container)
                                           : hov ? theme_hover(g_pal.primary_container) : g_pal.primary_container),
                          st.FrameRounding);
    } else if (hov || held) {
        dl->AddRectFilled(p, b, col32(g_pal.on_surface, held ? 0.12f : 0.06f), st.FrameRounding);
    }
    const ImU32 fg = col32(active ? g_pal.on_primary_container : hov ? g_pal.on_surface : g_pal.on_surface_variant);
    dl->AddText(ImVec2(floorf(p.x + (w - tw) * 0.5f), floorf(p.y + (h - ImGui::GetFontSize()) * 0.5f)), fg, label);
    return clicked;
}

static int search_input_cb(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackAlways && s_ui.select_all) {
        s_ui.select_all = false;
        d->SelectAll();
    }
    return 0;
}

static const char* hit_kind_label(u8 kind) {
    switch (kind) {
        case SHIT_USER: return "You";
        case SHIT_ASSISTANT: return "Assistant";
        case SHIT_TOOL: return "Tool";
        case SHIT_ATTACHMENT: return "File";
        default: return "Note";
    }
}

static void draw_group_row(ImDrawList* dl, u32 row_idx, const VisRow& r, f32 x0, f32 w, f32 fs, u64 now_ms) {
    const SessionHitGroup& g = s_ui.res.groups.data[r.group];
    const ImVec2 a(x0, r.y), b(x0 + w, r.y + r.h);
    const bool sel = ((i32)row_idx == s_ui.sel_row);
    const bool collapsed = is_collapsed(g.header.project, g.header.id);
    const bool archived = (g.header.flags & SESSION_ARCHIVED) != 0;
    const f32 round = ImGui::GetStyle().FrameRounding;
    const f32 chev_w = px(fs * 1.55f);

    ImGui::PushID((int)row_idx);
    ImGui::SetCursorScreenPos(a);
    const bool chev_clicked = ImGui::InvisibleButton("##chev", ImVec2(chev_w, r.h));
    const bool chev_hov = ImGui::IsItemHovered();
    ImGui::SetCursorScreenPos(ImVec2(a.x + chev_w, a.y));
    const bool row_clicked = ImGui::InvisibleButton("##grp", ImVec2(w - chev_w > 1.0f ? w - chev_w : 1.0f, r.h));
    const bool mid_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Middle);
    const bool hov = chev_hov || ImGui::IsItemHovered();
    ImGui::PopID();

    if (chev_clicked) {
        s_ui.sel_row = (i32)row_idx;
        toggle_collapsed(g.header.project, g.header.id);
    } else if (row_clicked) {
        s_ui.sel_row = (i32)row_idx;
        activate_row(row_idx, false);
    } else if (mid_clicked) {
        activate_row(row_idx, true);
    }

    if (sel) {
        dl->AddRectFilled(a, b, col32(g_pal.primary_container, theme_is_dark() ? 0.55f : 0.65f), round);
    } else {
        dl->AddRectFilled(a, b, col32(g_pal.container, theme_is_dark() ? 0.55f : 0.70f), round);
        if (hov) ui_hot_rect(dl, a, b);
    }

    const f32 cy = a.y + r.h * 0.5f;
    const f32 small = px(fs * 0.86f);
    const ImU32 dim = col32(g_pal.on_surface_variant);
    ui_icon(dl, ImVec2(a.x + chev_w * 0.52f, cy), collapsed ? ICON_CHEVRON_RIGHT : ICON_CHEVRON_DOWN,
            px(fs * 0.65f), chev_hov ? col32(g_pal.on_surface) : dim);

    const bool is_chats = !strcmp(g.header.project, CHATS_ID);
    ui_icon(dl, ImVec2(a.x + chev_w + px(fs * 0.55f), cy), is_chats ? ICON_CHAT : ICON_FOLDER,
            px(fs * 0.92f), col32(archived ? g_pal.on_surface_variant : g_pal.primary, 0.92f));

    // Right-aligned relative time + match count badge.
    char ago[40] = "";
    const u64 ts = g.header.mtime_ms ? g.header.mtime_ms : g.header.created_ms;
    if (ts) sui_relative_time(now_ms, ts, ago, sizeof(ago));
    char cnt[24];
    if (g.total_matches > 0) snprintf(cnt, sizeof(cnt), "%u", g.total_matches);
    else str_copy(cnt, sizeof(cnt), "title");

    f32 right_x = b.x - px(fs * 0.6f);
    if (ago[0]) {
        const f32 aw = text_width(g_fonts.regular, small, ago, nullptr);
        right_x -= aw;
        dl->AddText(g_fonts.regular, small, ImVec2(right_x, px(cy - small * 0.5f)), dim, ago);
        right_x -= px(fs * 0.55f);
    }
    {
        const f32 cw = text_width(g_fonts.bold, small, cnt, nullptr);
        const f32 pw = cw + px(fs * 0.75f), ph = px(small * 1.38f);
        right_x -= pw;
        const ImVec2 pa(right_x, px(cy - ph * 0.5f));
        dl->AddRectFilled(pa, ImVec2(pa.x + pw, pa.y + ph), col32(g_pal.container_high), ph * 0.5f);
        dl->AddText(g_fonts.bold, small, ImVec2(px(pa.x + (pw - cw) * 0.5f), px(cy - small * 0.5f) - 1),
                    col32(g_pal.on_surface_variant), cnt);
        right_x -= px(fs * 0.55f);
    }

    // Reserve space for the "Archived" badge when this session is archived.
    f32 arch_w = 0.0f;
    const char* arch_txt = ICON_ARCHIVE " Archived";
    if (archived) arch_w = text_width(g_fonts.regular, small, arch_txt, nullptr) + px(fs * 0.85f);

    const f32 text_max = right_x - (archived ? arch_w + px(fs * 0.45f) : 0.0f);
    f32 tx = a.x + chev_w + px(fs * 1.3f);
    const f32 ty = px(cy - fs * 0.5f) - 1;

    dl->PushClipRect(ImVec2(tx, a.y), ImVec2(text_max > tx ? text_max : tx, b.y), true);
    const f32 prj_w = text_width(g_fonts.regular, fs, g.project_name, nullptr);
    const char* sep = " / ";
    const f32 sep_w = text_width(g_fonts.regular, fs, sep, nullptr);
    if (tx + prj_w + sep_w + px(fs * 4.0f) < text_max) {
        dl->AddText(g_fonts.regular, fs, ImVec2(tx, ty), dim, g.project_name);
        dl->AddText(g_fonts.regular, fs, ImVec2(tx + prj_w, ty), col32(g_pal.outline), sep);
        tx += prj_w + sep_w;
    }

    const char* title = g.header.title[0] ? g.header.title : "Untitled session";
    if (g.title_matched && g.header.title[0])
        draw_highlight_span(dl, g_fonts.bold, fs, ImVec2(tx, ty), text_max, a.y, r.h,
                            title, (u32)strlen(title), g.title_hl_start, g.title_hl_end, sel);
    const f32 after_title = draw_ellipsized(dl, g_fonts.bold, fs, ImVec2(tx, ty), text_max,
                                            col32(archived ? g_pal.on_surface_variant : g_pal.on_surface), title);
    dl->PopClipRect();

    if (archived && text_max > a.x + chev_w) {
        const f32 ph = px(small * 1.4f);
        const f32 bx = after_title + px(fs * 0.45f) <= right_x - arch_w ? after_title + px(fs * 0.45f) : right_x - arch_w;
        const ImVec2 ba(bx, px(cy - ph * 0.5f));
        dl->AddRectFilled(ba, ImVec2(ba.x + arch_w, ba.y + ph), col32(g_pal.container_high), round * 0.8f);
        dl->AddRect(ba, ImVec2(ba.x + arch_w, ba.y + ph), col32(g_pal.outline_variant), round * 0.8f);
        const f32 tw = text_width(g_fonts.regular, small, arch_txt, nullptr);
        dl->AddText(g_fonts.regular, small, ImVec2(px(ba.x + (arch_w - tw) * 0.5f), px(cy - small * 0.5f) - 1), dim, arch_txt);
    }
}

static void draw_hit_row(ImDrawList* dl, u32 row_idx, const VisRow& r, f32 x0, f32 w, f32 fs) {
    const ImVec2 a(x0, r.y), b(x0 + w, r.y + r.h);
    const bool sel = ((i32)row_idx == s_ui.sel_row);
    const f32 round = ImGui::GetStyle().FrameRounding;

    ImGui::PushID((int)row_idx);
    ImGui::SetCursorScreenPos(a);
    const bool clicked = ImGui::InvisibleButton("##hit", ImVec2(w, r.h));
    const bool mid_clicked = ImGui::IsItemClicked(ImGuiMouseButton_Middle);
    const bool hov = ImGui::IsItemHovered();
    ImGui::PopID();

    if (clicked) {
        s_ui.sel_row = (i32)row_idx;
        activate_row(row_idx, false);
    } else if (mid_clicked) {
        activate_row(row_idx, true);
    }

    if (sel) dl->AddRectFilled(a, b, col32(g_pal.primary_container, theme_is_dark() ? 0.62f : 0.72f), round);
    else if (hov) ui_hot_rect(dl, a, b);

    const f32 small = px(fs * 0.84f);
    const f32 body_sz = px(fs * 0.94f);
    const f32 cy = a.y + r.h * 0.5f;
    const f32 indent = px(fs * 1.9f);

    if (r.kind == ROW_MORE) {
        const SessionHitGroup& g = s_ui.res.groups.data[r.group];
        char more[96];
        snprintf(more, sizeof(more), "+ %u more matches in this chat", g.total_matches - g.hit_count);
        dl->AddText(g_fonts.regular, small, ImVec2(a.x + indent, px(cy - small * 0.5f)), col32(g_pal.primary), more);
        return;
    }

    const SessionHit& h = s_ui.res.hits.data[r.hit];
    const char* role_lbl = hit_kind_label(h.kind);
    const ImU32 role_col = h.kind == SHIT_USER ? col32(g_pal.primary) : col32(g_pal.on_surface_variant);
    dl->AddText(h.kind == SHIT_USER ? g_fonts.bold : g_fonts.regular, small,
                ImVec2(a.x + indent, px(cy - small * 0.5f)), role_col, role_lbl);

    const f32 sx = a.x + indent + px(fs * 4.5f);
    const f32 max_x = b.x - px(fs * 0.6f);
    if (sx >= max_x) return;

    ImFont* sfont = h.kind == SHIT_TOOL ? g_fonts.mono : g_fonts.regular;
    const f32 sz = h.kind == SHIT_TOOL ? small : body_sz;
    const ImVec2 tp(sx, px(cy - sz * 0.5f) - 1);

    dl->PushClipRect(ImVec2(sx, a.y), ImVec2(max_x, b.y), true);
    draw_highlight_span(dl, sfont, sz, tp, max_x, a.y, r.h,
                        h.snippet, (u32)strlen(h.snippet), h.hl_start, h.hl_end, sel);
    draw_ellipsized(dl, sfont, sz, tp, max_x,
                    col32(sel ? g_pal.on_primary_container : g_pal.on_surface), h.snippet);
    dl->PopClipRect();
}

// ---- public API & frame hook -----------------------------------------------------------------------------

void chat_search_ui_open() {
    char sel[sizeof(s_ui.buf)];
    if (textsel_selected_line(sel, sizeof(sel))) {
        str_copy(s_ui.buf, sizeof(s_ui.buf), sel);
        if (s_ui.input_id && ImGui::GetActiveID() == s_ui.input_id) ImGui::ClearActiveID();
    } else if (!s_ui.open && chat_find_is_open() && chat_find_query()[0]) {
        str_copy(s_ui.buf, sizeof(s_ui.buf), chat_find_query());
        s_ui.case_sensitive = chat_find_case_sensitive();
        s_ui.whole_word = chat_find_whole_word();
        if (s_ui.input_id && ImGui::GetActiveID() == s_ui.input_id) ImGui::ClearActiveID();
    }
    s_ui.open = true;
    s_ui.focus_win = true;
    s_ui.focus_in = true;
    s_ui.select_all = true;
    dispatch_scan(true);
    app_wake();
}

bool chat_search_ui_is_open() { return s_ui.open; }

// Dev: ADE_CHAT_SEARCH_ALL=<query>[;case][;word][;no-archived][;jump=N] opens Search all chats on startup.
static i32 s_dev_jump = -1;

static void dev_setup() {
    static u32 s_frames;
    if (++s_frames != 3) return;
    char env[320];
    const DWORD n = GetEnvironmentVariableA("ADE_CHAT_SEARCH_ALL", env, sizeof(env));
    if (!n || n >= sizeof(env)) return;
    char* opt = strchr(env, ';');
    if (opt) {
        *opt++ = 0;
        while (opt && *opt) {
            char* next = strchr(opt, ';');
            if (next) *next++ = 0;
            if (!strcmp(opt, "case")) s_ui.case_sensitive = true;
            else if (!strcmp(opt, "word")) s_ui.whole_word = true;
            else if (!strcmp(opt, "no-archived")) g_config.search_archived = false;
            else if (!strcmp(opt, "archived")) g_config.search_archived = true;
            else if (!strncmp(opt, "jump=", 5)) s_dev_jump = (i32)strtoul(opt + 5, nullptr, 10);
            opt = next;
        }
    }
    str_copy(s_ui.buf, sizeof(s_ui.buf), env);
    s_ui.open = true;
    s_ui.focus_win = true;
    s_ui.focus_in = true;
    dispatch_scan();
}

APP_HOOK(chat_search_ui_frame, HOOK_FRAME) {
    dev_setup();

    // Pick up finished background scan results.
    if (s_has_done) {
        AcquireSRWLockExclusive(&s_lock);
        if (s_has_done) {
            s_has_done = false;
            if (s_done_gen == s_ui.active_gen) {
                const SessionSearchResult tmp = s_ui.res;
                s_ui.res = s_done_res;
                s_done_res = tmp;
                session_search_result_clear(&s_done_res);
                s_ui.searching = false;
                s_ui.sel_row = -1;
                s_ui.scroll_to_sel = true;
            }
        }
        ReleaseSRWLockExclusive(&s_lock);
    }

    if (!s_ui.open) return;

    ui_next_window_size(58.0f, 38.0f);
    if (s_ui.focus_win) {
        ImGui::SetNextWindowFocus();
        s_ui.focus_win = false;
    }

    if (!ui_begin_dialog("Search all chats###chat_search_ui", &s_ui.open,
                         ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }

    const ImGuiStyle& st = ImGui::GetStyle();
    const ImGuiIO& io = ImGui::GetIO();
    const f32 fs = ImGui::GetFontSize();
    rebuild_rows(fs);

    const bool win_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const bool active_in = s_ui.input_id != 0 && ImGui::GetActiveID() == s_ui.input_id;

    if (win_focused && io.KeyCtrl && !io.KeyShift && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        ImGui::SetKeyOwner(ImGuiKey_F, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
        s_ui.focus_in = true;
        s_ui.select_all = true;
    }

    // Intercept Esc and Up/Down/PgUp/PgDn/Enter while the search box or dialog is focused.
    bool close_now = false;
    bool enter_now = false;
    i32 move_delta = 0;
    if ((active_in || win_focused) && !io.KeyCtrl && !io.KeyAlt) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
            close_now = true;
        } else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
            ImGui::SetKeyOwner(ImGuiKey_DownArrow, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
            move_delta = 1;
        } else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
            ImGui::SetKeyOwner(ImGuiKey_UpArrow, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
            move_delta = -1;
        } else if (ImGui::IsKeyPressed(ImGuiKey_PageDown, true)) {
            ImGui::SetKeyOwner(ImGuiKey_PageDown, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
            move_delta = 10;
        } else if (ImGui::IsKeyPressed(ImGuiKey_PageUp, true)) {
            ImGui::SetKeyOwner(ImGuiKey_PageUp, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
            move_delta = -10;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
            ImGui::SetKeyOwner(ImGuiKey_Enter, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, ImGui::GetID("##csa_keys"), ImGuiInputFlags_LockThisFrame);
            enter_now = true;
        }
    }

    if (move_delta != 0 && s_ui.rows.count > 0) {
        i32 next = (s_ui.sel_row < 0 ? 0 : s_ui.sel_row) + move_delta;
        if (next < 0) next = 0;
        if ((u32)next >= s_ui.rows.count) next = (i32)s_ui.rows.count - 1;
        s_ui.sel_row = next;
        s_ui.scroll_to_sel = true;
    }

    // ---- Search box ----
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const f32 avail_w = ImGui::GetContentRegionAvail().x;
    const f32 bar_h = px(ImGui::GetFrameHeight() + fs * 0.45f);
    const f32 btn_h = px(ImGui::GetFrameHeight());
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 round = px(fs * 0.42f);

    dl->AddRectFilled(p0, ImVec2(p0.x + avail_w, p0.y + bar_h),
                      col32(theme_is_dark() ? g_pal.container_high : g_pal.surface), round);
    dl->AddRect(p0, ImVec2(p0.x + avail_w, p0.y + bar_h),
                col32(active_in ? theme_mix(g_pal.outline_variant, g_pal.primary, 0.75f)
                                : theme_mix(g_pal.outline_variant, g_pal.outline, 0.28f)),
                round, active_in ? 1.5f : 1.0f);

    const f32 pad_x = px(fs * 0.6f);
    const f32 gap = px(st.ItemSpacing.x * 0.45f);
    const f32 ry = p0.y + px((bar_h - btn_h) * 0.5f);
    const f32 case_w = floorf(ImGui::CalcTextSize("Aa").x + st.FramePadding.x * 1.8f);
    const f32 word_w = floorf(ImGui::CalcTextSize("ab").x + st.FramePadding.x * 1.8f);
    const bool has_q = s_ui.buf[0] != 0;
    const f32 clear_w = has_q ? btn_h + gap : 0.0f;
    const f32 right_w = clear_w + case_w + gap + word_w;

    ui_icon(dl, ImVec2(p0.x + pad_x + px(fs * 0.48f), p0.y + bar_h * 0.5f), ICON_SEARCH, px(fs * 0.95f),
            col32(active_in ? g_pal.primary : g_pal.on_surface_variant));
    const f32 in_x = p0.x + pad_x + px(fs * 1.35f);
    const f32 right_x = p0.x + avail_w - pad_x - right_w;
    const f32 in_w = right_x - in_x > px(fs * 4.0f) ? right_x - in_x : px(fs * 4.0f);

    ImGui::SetCursorScreenPos(ImVec2(in_x, ry));
    ImGui::SetNextItemWidth(in_w);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    if (s_ui.focus_in) {
        ImGui::SetKeyboardFocusHere();
        s_ui.focus_in = false;
    }
    ImGui::InputTextWithHint("##csa_in", "Search prompts, replies, tool calls, and chat titles\xE2\x80\xA6",
                             s_ui.buf, sizeof(s_ui.buf), ImGuiInputTextFlags_CallbackAlways, search_input_cb);
    s_ui.input_id = ImGui::GetItemID();
    const bool edited = ImGui::IsItemEdited();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);

    f32 bx = right_x;
    bool clear_clicked = false;
    if (has_q) {
        ImGui::SetCursorScreenPos(ImVec2(bx, ry));
        if (ui_icon_button("##csa_clear", ICON_CLOSE, "Clear search", btn_h)) clear_clicked = true;
        bx += btn_h + gap;
    }
    ImGui::SetCursorScreenPos(ImVec2(bx, ry));
    const bool tog_case = pill_toggle("##csa_case", "Aa", s_ui.case_sensitive, "Match case", btn_h);
    bx += case_w + gap;
    ImGui::SetCursorScreenPos(ImVec2(bx, ry));
    const bool tog_word = pill_toggle("##csa_word", "ab", s_ui.whole_word, "Match whole word", btn_h);

    if (clear_clicked) {
        s_ui.buf[0] = 0;
        if (s_ui.input_id && ImGui::GetActiveID() == s_ui.input_id) ImGui::ClearActiveID();
        s_ui.focus_in = true;
        dispatch_scan();
    } else if (edited || tog_case || tog_word) {
        if (tog_case) s_ui.case_sensitive = !s_ui.case_sensitive;
        if (tog_word) s_ui.whole_word = !s_ui.whole_word;
        dispatch_scan();
    }

    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + bar_h + px(st.ItemSpacing.y * 0.7f)));

    // ---- Filter row: "Include archived" (default on) + summary status ----
    const f32 filter_y = ImGui::GetCursorScreenPos().y;
    if (ui_checkbox("Include archived", &g_config.search_archived)) {
        state_config_changed();
        dispatch_scan();
    }

    char status[128] = "";
    if (!s_ui.buf[0]) {
        str_copy(status, sizeof(status), "\xE2\x86\x91\xE2\x86\x93 select  \xC2\xB7  Enter open  \xC2\xB7  Esc close");
    } else if (s_ui.searching && !s_ui.res.groups.count) {
        str_copy(status, sizeof(status), "Searching\xE2\x80\xA6");
    } else if (!s_ui.res.groups.count) {
        str_copy(status, sizeof(status), "No matches");
    } else {
        const u32 m = s_ui.res.total_matches, c = s_ui.res.groups.count;
        snprintf(status, sizeof(status), "%u %s in %u %s%s",
                 m, m == 1 ? "match" : "matches",
                 c, c == 1 ? "chat" : "chats",
                 s_ui.searching ? " \xC2\xB7 updating\xE2\x80\xA6" : (s_ui.res.truncated ? " (capped)" : ""));
    }
    if (status[0]) {
        const f32 small = px(fs * 0.88f);
        const f32 sw = text_width(g_fonts.regular, small, status, nullptr);
        const f32 sx = p0.x + avail_w - sw;
        const bool no_hit = s_ui.buf[0] && !s_ui.searching && !s_ui.res.groups.count;
        if (sx > ImGui::GetItemRectMax().x + px(fs * 0.8f))
            dl->AddText(g_fonts.regular, small,
                        ImVec2(sx, filter_y + px((ImGui::GetFrameHeight() - small) * 0.5f)),
                        col32(no_hit ? g_pal.error : g_pal.on_surface_variant), status);
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Rebuild rows if a dispatch cleared them this frame.
    rebuild_rows(fs);

    // ---- Results child list ----
    if (ImGui::BeginChild("##csa_results", ImVec2(0, 0), ImGuiChildFlags_None)) {
        const f32 list_w = ImGui::GetContentRegionAvail().x;
        if (!s_ui.buf[0]) {
            ImGui::Dummy(ImVec2(0, px(fs * 1.4f)));
            const char* msg = "Search across all your chats and project sessions.";
            const f32 mw = text_width(g_fonts.regular, fs, msg, nullptr);
            if (list_w > mw) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + px((list_w - mw) * 0.5f));
            ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
            ImGui::TextUnformatted(msg);
            ImGui::PopStyleColor();
        } else if (!s_ui.rows.count && !s_ui.searching) {
            ImGui::Dummy(ImVec2(0, px(fs * 1.4f)));
            const char* msg = g_config.search_archived
                                  ? "No matches found in any chat."
                                  : "No matches in active chats (enable \xE2\x80\x9CInclude archived\xE2\x80\x9D to search archived chats too).";
            const f32 mw = text_width(g_fonts.regular, fs, msg, nullptr);
            if (list_w > mw) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + px((list_w - mw) * 0.5f));
            ImGui::PushStyleColor(ImGuiCol_Text, g_pal.on_surface_variant);
            ImGui::TextUnformatted(msg);
            ImGui::PopStyleColor();
        } else if (s_ui.rows.count > 0) {
            ImGuiWindow* cwin = ImGui::GetCurrentWindow();
            const f32 view_h = cwin->InnerRect.GetHeight();
            f32 scroll_y = ImGui::GetScrollY();

            if (s_ui.scroll_to_sel && s_ui.sel_row >= 0 && (u32)s_ui.sel_row < s_ui.rows.count) {
                s_ui.scroll_to_sel = false;
                const VisRow& sr = s_ui.rows.data[s_ui.sel_row];
                const f32 pad_v = px(fs * 0.5f);
                if (sr.y < scroll_y + pad_v) {
                    scroll_y = sr.y > pad_v ? sr.y - pad_v : 0.0f;
                    ImGui::SetScrollY(scroll_y);
                } else if (sr.y + sr.h > scroll_y + view_h - pad_v) {
                    scroll_y = sr.y + sr.h + pad_v - view_h;
                    if (scroll_y < 0.0f) scroll_y = 0.0f;
                    ImGui::SetScrollY(scroll_y);
                }
            }

            const ImVec2 origin = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(list_w, s_ui.rows_total_h));

            const f32 vis_y0 = scroll_y - px(fs * 3.0f);
            const f32 vis_y1 = scroll_y + view_h + px(fs * 3.0f);
            ImDrawList* cdl = ImGui::GetWindowDrawList();
            const u64 now_ms = tr_now_ms();

            // Binary-search first visible row.
            u32 lo = 0, hi = s_ui.rows.count;
            while (lo < hi) {
                const u32 mid = lo + (hi - lo) / 2;
                if (s_ui.rows.data[mid].y + s_ui.rows.data[mid].h < vis_y0) lo = mid + 1;
                else hi = mid;
            }
            for (u32 i = lo; i < s_ui.rows.count; ++i) {
                VisRow vr = s_ui.rows.data[i];
                if (vr.y > vis_y1) break;
                vr.y += origin.y;
                if (vr.kind == ROW_GROUP) draw_group_row(cdl, i, vr, origin.x, list_w, fs, now_ms);
                else draw_hit_row(cdl, i, vr, origin.x, list_w, fs);
            }
        }
    }
    ImGui::EndChild();

    ImGui::End();

    if (s_dev_jump >= 0 && !s_ui.searching && (u32)s_dev_jump < s_ui.rows.count) {
        const u32 target_row = (u32)s_dev_jump;
        s_dev_jump = -1;
        activate_row(target_row, false);
    } else if (enter_now && s_ui.sel_row >= 0 && (u32)s_ui.sel_row < s_ui.rows.count) {
        activate_row((u32)s_ui.sel_row, false);
    }
    if (close_now) s_ui.open = false;
}
