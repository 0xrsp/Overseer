// Ctrl+F find bar and match highlighting for the Chat panel (app/chat_find.h).
#include "app/chat_find.h"
#include "app/app.h"
#include "app/browser_panel.h"
#include "app/chat_internal.h"
#include "app/icons.h"
#include "app/md_flow.h"
#include "app/panel.h"
#include "app/text_select.h"
#include "app/theme.h"
#include "app/ui_widgets.h"
#include "project/prompt.h"
#include "sane_term.h"
#include "text/suggest.h"
#include "zc/str.h"
#include "imgui_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

namespace {

enum ScrollReq : u8 { SCROLL_NONE = 0, SCROLL_NEAREST = 1, SCROLL_STEP = 2 };

struct FindState {
    bool open;
    bool can_open;
    bool case_sensitive;
    bool whole_word;
    bool focus_req;
    bool select_all_req;
    u8 scroll_req;              // ScrollReq
    bool fresh_open;            // pick match near current viewport on new search
    char buf[256];
    ImGuiID input_id;
    f32 col_w;
    u32 last_vis_msg;

    Vec<ChatMatch> matches;
    i32 current;                // -1 when none
    ChatMatch anchor;
    bool has_anchor;
    bool jump_pending;
    ChatMatch jump_target;
    u64 index_sig;
    const Transcript* last_tr;  // detect transcript switches

    MdDoc scratch_doc;
    Vec<char> scratch_buf;
};

// Active per-message draw / measure context.
struct DrawCtx {
    bool active;
    bool measure;
    bool block_has_matches;
    u32 msg;
    u32 part;
    u8 sub;
    u32 block;
    u32 run_off;
    u32 msg_first, msg_end;     // slice of s_find.matches for `msg`
    u32 sub_first, sub_end;     // slice for (msg, part, sub, block)

    // Coalesced outer border for the active match across adjacent inline spans on one line.
    bool border_valid;
    ImDrawList* border_dl;
    f32 bx0, by0, bx1, by1;

    // Target Y measurement (relative to message top) when measure == true.
    bool measure_found;
    f32 measure_y0, measure_y1;
};

}  // namespace

static FindState s_find = { false, false, false, false, false, false, SCROLL_NONE, false, {}, 0, 600.0f, 0,
                            {}, -1, {}, false, false, {}, 0, nullptr, {}, {} };
static DrawCtx s_ctx;

APP_HOOK(chat_find_shutdown, HOOK_SHUTDOWN) {
    vec_free(&s_find.matches);
    md_free(&s_find.scratch_doc);
    vec_free(&s_find.scratch_buf);
}

bool chat_find_is_open() { return s_find.open; }
bool chat_find_can_open() { return s_find.can_open; }
const char* chat_find_query() { return s_find.buf; }
bool chat_find_case_sensitive() { return s_find.case_sensitive; }
bool chat_find_whole_word() { return s_find.whole_word; }

static bool attached_text_part(const ChatPart* p) { return p->kind == PART_TEXT && p->name && p->name[0]; }
static bool app_note_part(const ChatPart* p) { return p->kind == PART_TEXT && (p->flags & PF_APP_NOTE); }

static ImU32 match_fill_col(bool active) {
    const bool dk = theme_is_dark();
    return col32(g_pal.warn, active ? (dk ? 0.44f : 0.36f) : (dk ? 0.22f : 0.20f));
}
static ImU32 match_border_col() { return col32(g_pal.warn, 0.92f); }

static void flush_active_border() {
    if (!s_ctx.border_valid) return;
    if (s_ctx.border_dl && s_ctx.bx1 > s_ctx.bx0)
        s_ctx.border_dl->AddRect(ImVec2(s_ctx.bx0, s_ctx.by0), ImVec2(s_ctx.bx1, s_ctx.by1), match_border_col(), 2.0f);
    s_ctx.border_valid = false;
}

static void add_active_border(ImDrawList* dl, f32 x0, f32 y0, f32 x1, f32 y1) {
    const f32 lh = y1 - y0;
    if (s_ctx.border_valid && s_ctx.border_dl == dl && fabsf(s_ctx.by0 - y0) < 1.0f && fabsf(s_ctx.by1 - y1) < 1.0f &&
        x0 <= s_ctx.bx1 + lh * 0.6f && x1 >= s_ctx.bx0 - lh * 0.6f) {
        if (x0 < s_ctx.bx0) s_ctx.bx0 = x0;
        if (x1 > s_ctx.bx1) s_ctx.bx1 = x1;
        return;
    }
    flush_active_border();
    s_ctx.border_valid = true;
    s_ctx.border_dl = dl;
    s_ctx.bx0 = x0;
    s_ctx.by0 = y0;
    s_ctx.bx1 = x1;
    s_ctx.by1 = y1;
}

static void record_measure_y(f32 y0, f32 y1) {
    if (!s_ctx.measure_found) {
        s_ctx.measure_found = true;
        s_ctx.measure_y0 = y0;
        s_ctx.measure_y1 = y1;
    } else {
        if (y0 < s_ctx.measure_y0) s_ctx.measure_y0 = y0;
        if (y1 > s_ctx.measure_y1) s_ctx.measure_y1 = y1;
    }
}

// ---- indexing --------------------------------------------------------------------------------------------

static u64 fnv_mix(u64 h, const void* data, size_t len) {
    const u8* p = (const u8*)data;
    for (size_t i = 0; i < len; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static u64 fnv_u64(u64 h, u64 v) { return fnv_mix(h, &v, sizeof(v)); }

static u64 compute_sig(const Transcript* t, const StreamAccum* live) {
    u64 h = 0xcbf29ce484222325ull;
    h = fnv_u64(h, (u64)(uintptr_t)t);
    h = fnv_u64(h, chat_state()->gen);
    h = fnv_u64(h, t ? t->msgs.count : 0);
    h = fnv_u64(h, t ? t->parts.count : 0);
    h = fnv_u64(h, chat_open_gen());
    const u8 flags = (s_find.case_sensitive ? 1u : 0u) | (s_find.whole_word ? 2u : 0u);
    h = fnv_mix(h, &flags, 1);
    h = fnv_mix(h, s_find.buf, strlen(s_find.buf) + 1);
    if (live) {
        h = fnv_u64(h, live->count + 1);
        h = fnv_u64(h, ((u64)live->stop << 8) | (live->error ? 1u : 0u));
        if (live->error && live->error_msg[0]) h = fnv_mix(h, live->error_msg, strlen(live->error_msg));
        for (u32 b = 0; b < live->count && b < STREAM_MAX_BLOCKS; ++b) {
            const StreamBlock* sb = &live->blocks[b];
            h = fnv_u64(h, ((u64)sb->kind << 16) | ((u64)sb->flags << 8) | (sb->open ? 1u : 0u));
            h = fnv_u64(h, sb->text.count);
        }
    }
    return h;
}

static void index_md(u64 key, const char* text, u32 len, u32 qlen, u32 msg, u32 part) {
    if (!text || !len) return;
    if (const MdCached* c = md_cache_peek(key, text, len)) {
        chat_search_md(&c->doc, s_find.buf, qlen, s_find.case_sensitive, s_find.whole_word,
                       msg, part, &s_find.scratch_buf, &s_find.matches);
        return;
    }
    md_parse(&s_find.scratch_doc, text, len);
    chat_search_md(&s_find.scratch_doc, s_find.buf, qlen, s_find.case_sensitive, s_find.whole_word,
                   msg, part, &s_find.scratch_buf, &s_find.matches);
}

static void index_plain(const char* text, u32 len, u32 qlen, u32 msg, u32 part, u8 sub, u32 block = 0) {
    if (!text || !len) return;
    chat_search_text(text, len, s_find.buf, qlen, s_find.case_sensitive, s_find.whole_word,
                     msg, part, sub, block, &s_find.matches);
}

static u32 skip_thumbs(const ChatMsg* m, u32 i, f32 w) {
    u32 e = i;
    while (e < m->part_count && chat_part_is_thumb(&m->parts[e], w)) ++e;
    return e;
}

static void index_message(const ChatMsg* m, u32 qlen) {
    const f32 col_w = s_find.col_w > 64.0f ? s_find.col_w : 600.0f;
    if (m->role == ROLE_USER) {
        for (u32 i = 0; i < m->part_count; ++i) {
            const ChatPart* p = &m->parts[i];
            if (p->kind != PART_TEXT || attached_text_part(p) || app_note_part(p)) continue;
            if (p->text_len) index_md(p->key, p->text, p->text_len, qlen, m->index, i);
        }
        for (u32 i = 0; i < m->part_count; ++i) {
            const ChatPart* p = &m->parts[i];
            const u32 slot = m->part_count + i;
            if (chat_part_is_thumb(p, col_w)) {
                i = skip_thumbs(m, i, col_w) - 1;
            } else if (p->kind == PART_IMAGE || p->kind == PART_DOCUMENT || attached_text_part(p)) {
                char label[200];
                chat_attachment_label(p, label, sizeof(label));
                index_plain(label, (u32)strlen(label), qlen, m->index, slot, CHAT_SUB_ATTACHMENT);
            } else if (p->kind == PART_NOTICE) {
                index_plain(p->text, p->text_len, qlen, m->index, slot, CHAT_SUB_MAIN);
            } else if (app_note_part(p)) {
                char label[340];
                const char* body = nullptr;
                u32 body_len = 0;
                chat_app_note_texts(p, label, sizeof(label), &body, &body_len);
                index_plain(label, (u32)strlen(label), qlen, m->index, slot, CHAT_SUB_HEAD);
                if (chat_part_open(p->key) && body_len)
                    index_md(p->key ^ 0x5bd1e995ull, body, body_len, qlen, m->index, slot);
            } else if (p->kind == PART_TOOL_RESULT && !chat_result_has_call(p->id)) {
                ChatRun run;
                if (!chat_run_find(p->seq, &run) || chat_part_open(run.key)) {
                    const bool open = chat_part_open(p->key);
                    ChatToolTexts tt;
                    chat_result_texts(p, open, &tt);
                    index_plain(tt.title, (u32)strlen(tt.title), qlen, m->index, slot, CHAT_SUB_HEAD);
                    if (open && tt.output_len)
                        index_plain(tt.output, tt.output_len, qlen, m->index, slot, CHAT_SUB_TOOL_OUTPUT);
                }
            }
        }
        return;
    }

    const u32* pair = chat_msg_pairs(m);
    const f32 indent = px(chat_metrics().size * 0.9f);
    for (u32 i = 0; i < m->part_count; ++i) {
        const ChatPart* p = &m->parts[i];
        f32 pw = col_w;
        ChatRun run;
        if (chat_run_find(p->seq, &run)) {
            const bool run_open = chat_part_open(run.key);
            if (p->seq == run.first) {
                ChatRunTexts rt;
                chat_run_texts(&run, run_open, &rt);
                index_plain(rt.title, (u32)strlen(rt.title), qlen, m->index, i, CHAT_SUB_RUN_TITLE, 0);
                if (rt.running_closed) {
                    index_plain(rt.running_name, (u32)strlen(rt.running_name), qlen, m->index, i, CHAT_SUB_RUN_SUMMARY, 0);
                    if (rt.summary[0])
                        index_plain(rt.summary, (u32)strlen(rt.summary), qlen, m->index, i, CHAT_SUB_RUN_SUMMARY, 1);
                } else if (rt.summary[0]) {
                    index_plain(rt.summary, (u32)strlen(rt.summary), qlen, m->index, i, CHAT_SUB_RUN_SUMMARY, 0);
                }
            }
            if (!run_open) continue;
            pw = col_w > indent + 32.0f ? col_w - indent : col_w;
        }
        switch (p->kind) {
            case PART_TEXT: {
                const u32 vis_len = suggest_visible_len(p->text, p->text_len, m->live && p->open);
                if (vis_len) index_md(p->key, p->text, vis_len, qlen, m->index, i);
                break;
            }
            case PART_THINKING: {
                const bool redacted = (p->flags & PF_REDACTED) != 0;
                const char* head = redacted ? "Thinking (redacted)" : "Thinking";
                index_plain(head, (u32)strlen(head), qlen, m->index, i, CHAT_SUB_HEAD);
                if (chat_part_open(p->key) && p->text_len && !redacted)
                    index_md(p->key, p->text, p->text_len, qlen, m->index, i);
                break;
            }
            case PART_TOOL_CALL: {
                const ChatPart* res = pair && pair[i] != ~0u ? &m->parts[pair[i]] : nullptr;
                const bool open = chat_part_open(p->key);
                ChatToolTexts tt;
                chat_tool_texts(p, res, m->live, open, &tt);
                index_plain(tt.title, (u32)strlen(tt.title), qlen, m->index, i, CHAT_SUB_HEAD);
                if (tt.summary && tt.summary[0])
                    index_plain(tt.summary, (u32)strlen(tt.summary), qlen, m->index, i, CHAT_SUB_SUMMARY);
                if (open) {
                    if (tt.input_len) index_plain(tt.input, tt.input_len, qlen, m->index, i, CHAT_SUB_TOOL_INPUT);
                    if (tt.output_len) index_plain(tt.output, tt.output_len, qlen, m->index, i, CHAT_SUB_TOOL_OUTPUT);
                }
                break;
            }
            case PART_TOOL_RESULT:
                if (!(pair && pair[i] != ~0u) && !chat_result_has_call(p->id)) {
                    const bool open = chat_part_open(p->key);
                    ChatToolTexts tt;
                    chat_result_texts(p, open, &tt);
                    index_plain(tt.title, (u32)strlen(tt.title), qlen, m->index, i, CHAT_SUB_HEAD);
                    if (open && tt.output_len)
                        index_plain(tt.output, tt.output_len, qlen, m->index, i, CHAT_SUB_TOOL_OUTPUT);
                }
                break;
            case PART_NOTICE:
                index_plain(p->text, p->text_len, qlen, m->index, i, CHAT_SUB_MAIN);
                break;
            case PART_IMAGE:
                if (chat_part_is_thumb(p, pw)) {
                    i = skip_thumbs(m, i, pw) - 1;
                } else {
                    char label[200];
                    chat_attachment_label(p, label, sizeof(label));
                    index_plain(label, (u32)strlen(label), qlen, m->index, i, CHAT_SUB_ATTACHMENT);
                }
                break;
            case PART_DOCUMENT: {
                char label[200];
                chat_attachment_label(p, label, sizeof(label));
                index_plain(label, (u32)strlen(label), qlen, m->index, i, CHAT_SUB_ATTACHMENT);
                break;
            }
            default: break;
        }
    }
}

void chat_find_sync(const Transcript* t, const StreamAccum* live, u32 first_visible_msg) {
    s_find.last_vis_msg = first_visible_msg;
    if (s_find.jump_pending) {
        s_find.jump_pending = false;
        s_find.last_tr = t;
        s_find.anchor = s_find.jump_target;
        s_find.has_anchor = true;
        s_find.fresh_open = false;
        s_find.index_sig = 0;
        // Auto-expand a folded tool-call run when jumping directly to a match inside it.
        if (t && s_find.jump_target.sub != CHAT_SUB_RUN_TITLE && s_find.jump_target.sub != CHAT_SUB_RUN_SUMMARY) {
            u32 seq = ~0u;
            if (s_find.jump_target.msg < t->msgs.count) {
                const Msg* m = &t->msgs.data[s_find.jump_target.msg];
                if (m->role == ROLE_ASSISTANT && s_find.jump_target.part < m->part_count)
                    seq = m->first_part + s_find.jump_target.part;
            } else if (s_find.jump_target.msg == CHAT_MATCH_LIVE && live && s_find.jump_target.part < live->count) {
                seq = t->parts.count + s_find.jump_target.part;
            }
            ChatRun run;
            if (seq != ~0u && chat_run_find(seq, &run) && !chat_part_open(run.key)) {
                chat_part_toggle(run.key);
                chat_layout_invalidate();
            }
        }
    } else if (t != s_find.last_tr) {
        s_find.last_tr = t;
        s_find.has_anchor = false;
        s_find.fresh_open = true;
    }
    if (!s_find.open || !s_find.buf[0] || !t) {
        s_find.matches.count = 0;
        s_find.current = -1;
        s_find.index_sig = 0;
        return;
    }
    const u64 sig = compute_sig(t, live);
    if (sig == s_find.index_sig) return;
    s_find.index_sig = sig;

    s_find.matches.count = 0;
    const u32 qlen = (u32)strlen(s_find.buf);
    for (u32 i = 0; i < t->msgs.count && s_find.matches.count < CHAT_SEARCH_MAX_MATCHES; ++i) {
        const ChatMsg v = chat_msg_view(t, i);
        index_message(&v, qlen);
    }
    if (live && s_find.matches.count < CHAT_SEARCH_MAX_MATCHES) {
        const ChatMsg lv = chat_live_view(live);
        index_message(&lv, qlen);
    }

    if (!s_find.matches.count) {
        s_find.current = -1;
        return;
    }
    if (!s_find.fresh_open && s_find.has_anchor) {
        s_find.current = chat_search_pick_from(s_find.matches.data, s_find.matches.count, s_find.anchor);
    } else {
        ChatMatch vp_anchor = {};
        vp_anchor.msg = first_visible_msg < t->msgs.count ? first_visible_msg : CHAT_MATCH_LIVE;
        s_find.current = chat_search_pick_from(s_find.matches.data, s_find.matches.count, vp_anchor);
        s_find.fresh_open = false;
    }
    if (s_find.current >= 0 && (u32)s_find.current < s_find.matches.count) {
        s_find.anchor = s_find.matches.data[s_find.current];
        s_find.has_anchor = true;
    }
}

static void step_match(bool forward) {
    const Transcript* t = chat_transcript();
    const StreamAccum* live = chat_live();
    chat_find_sync(t, live, s_find.last_vis_msg);
    if (!s_find.matches.count) return;
    s_find.current = chat_search_step(s_find.matches.count, s_find.current, forward);
    if (s_find.current >= 0 && (u32)s_find.current < s_find.matches.count) {
        s_find.anchor = s_find.matches.data[s_find.current];
        s_find.has_anchor = true;
        s_find.scroll_req = SCROLL_STEP;
    }
}

bool chat_find_take_scroll(const Transcript* t, const StreamAccum* live, f32 col_w,
                           u32* out_msg, f32* out_rel_y0, f32* out_rel_y1, bool* out_step) {
    const u8 req = s_find.scroll_req;
    s_find.scroll_req = SCROLL_NONE;
    if (req == SCROLL_NONE || !s_find.open || s_find.current < 0 || (u32)s_find.current >= s_find.matches.count) return false;

    const ChatMatch target = s_find.matches.data[s_find.current];
    if (target.msg == CHAT_MATCH_LIVE) {
        if (!live) return false;
    } else if (!t || target.msg >= t->msgs.count) {
        return false;
    }

    const ChatMsg v = target.msg == CHAT_MATCH_LIVE ? chat_live_view(live) : chat_msg_view(t, target.msg);
    s_ctx = {};
    const f32 msg_h = chat_msg_draw(&v, ImVec2(0, 0), col_w, true);
    const bool found = s_ctx.measure_found;
    const f32 ry0 = found ? s_ctx.measure_y0 : 0.0f;
    const f32 ry1 = found ? s_ctx.measure_y1 : (msg_h > 0.0f ? msg_h : chat_metrics().line_h);
    s_ctx = {};

    *out_msg = target.msg;
    *out_rel_y0 = ry0;
    *out_rel_y1 = ry1;
    *out_step = (req == SCROLL_STEP);
    return true;
}

// ---- shortcuts & lifecycle -------------------------------------------------------------------------------

void chat_find_open_bar() {
    if (!s_find.can_open) return;
    char sel[sizeof(s_find.buf)];
    if (textsel_selected_line(sel, sizeof(sel))) {
        if (strcmp(s_find.buf, sel) != 0) {
            str_copy(s_find.buf, sizeof(s_find.buf), sel);
            s_find.index_sig = 0;
            s_find.fresh_open = true;
            s_find.has_anchor = false;
            if (s_find.input_id && ImGui::GetActiveID() == s_find.input_id) ImGui::ClearActiveID();
        }
    } else if (!s_find.open) {
        s_find.fresh_open = true;
    }
    s_find.open = true;
    s_find.focus_req = true;
    s_find.select_all_req = true;
    if (s_find.buf[0]) s_find.scroll_req = SCROLL_NEAREST;
}

void chat_find_open_at(const char* query, bool case_sensitive, bool whole_word, const ChatMatch* target) {
    str_copy(s_find.buf, sizeof(s_find.buf), query ? query : "");
    s_find.case_sensitive = case_sensitive;
    s_find.whole_word = whole_word;
    s_find.open = true;
    s_find.index_sig = 0;
    s_find.focus_req = true;
    s_find.select_all_req = true;
    if (s_find.input_id && ImGui::GetActiveID() == s_find.input_id) ImGui::ClearActiveID();
    if (target) {
        s_find.jump_pending = true;
        s_find.jump_target = *target;
        s_find.scroll_req = SCROLL_STEP;
    } else {
        s_find.jump_pending = false;
        s_find.fresh_open = true;
        s_find.has_anchor = false;
        s_find.scroll_req = s_find.buf[0] ? SCROLL_NEAREST : SCROLL_NONE;
    }
    app_wake();
}

void chat_find_close_bar() {
    if (!s_find.open) return;
    s_find.open = false;
    s_find.scroll_req = SCROLL_NONE;
    if (s_find.input_id && ImGui::GetActiveID() == s_find.input_id) ImGui::ClearActiveID();
    if (!chat_subview()) chat_composer_focus();
}

static bool shortcuts_allowed() {
    if (!s_find.can_open || browser_has_keyboard() || sane::has_keyboard()) return false;
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) return false;
    ImGuiContext* g = ImGui::GetCurrentContext();
    ImGuiWindow* nav = g ? g->NavWindow : nullptr;
    if (nav) {
        const PanelReg* p = panel_find(nav->RootWindow->Name);
        if (!p || p->dock == DOCK_FLOATING) return false;
        if (!strcmp(p->title, "Terminal")) return false;
        if (ImGui::GetIO().WantTextInput && strcmp(p->title, "Chat") != 0) return false;
    }
    return true;
}

// Dev: ADE_CHAT_FIND=<query>[;case][;word][;step=N] opens Find on startup for scripted verification.
static void dev_setup() {
    static u32 s_frames;
    if (++s_frames != 3) return;
    char env[300];
    const DWORD n = GetEnvironmentVariableA("ADE_CHAT_FIND", env, sizeof(env));
    if (!n || n >= sizeof(env)) return;
    u32 steps = 0;
    char* opt = strchr(env, ';');
    if (opt) {
        *opt++ = 0;
        while (opt && *opt) {
            char* next = strchr(opt, ';');
            if (next) *next++ = 0;
            if (!strcmp(opt, "case")) s_find.case_sensitive = true;
            else if (!strcmp(opt, "word")) s_find.whole_word = true;
            else if (!strncmp(opt, "step=", 5)) steps = (u32)strtoul(opt + 5, nullptr, 10);
            opt = next;
        }
    }
    str_copy(s_find.buf, sizeof(s_find.buf), env);
    s_find.open = true;
    s_find.fresh_open = true;
    s_find.focus_req = true;
    s_find.scroll_req = SCROLL_NEAREST;
    if (steps) {
        chat_find_sync(chat_transcript(), chat_live(), 0);
        for (u32 i = 0; i < steps; ++i) step_match(true);
    }
}

void chat_find_frame_begin(bool has_chat, f32 col_w) {
    s_find.can_open = has_chat;
    if (!has_chat) return;
    if (col_w > 0.0f) s_find.col_w = col_w;
    dev_setup();

    if (!shortcuts_allowed()) return;
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        chat_find_open_bar();
        ImGui::SetKeyOwner(ImGuiKey_F, ImGui::GetID("##chat_find_sc"), ImGuiInputFlags_LockThisFrame);
        return;
    }
    if (!io.KeyCtrl && !io.KeyAlt && (s_find.open || s_find.buf[0]) && ImGui::IsKeyPressed(ImGuiKey_F3, true)) {
        if (!s_find.open) {
            s_find.open = true;
            s_find.fresh_open = true;
        }
        step_match(!io.KeyShift);
        return;
    }
    if (s_find.open && !io.WantTextInput && !textsel_has() &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, ImGuiInputFlags_None, ImGuiKeyOwner_NoOwner)) {
        chat_find_close_bar();
        ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##chat_find_sc"), ImGuiInputFlags_LockThisFrame);
    }
}

// ---- draw / measure hooks --------------------------------------------------------------------------------

static void narrow_sub_range() {
    s_ctx.sub_first = s_ctx.sub_end = s_ctx.msg_first;
    s_ctx.block_has_matches = false;
    if (!s_ctx.active) return;
    u32 i = s_ctx.msg_first;
    while (i < s_ctx.msg_end) {
        const ChatMatch& m = s_find.matches.data[i];
        if (m.part > s_ctx.part || (m.part == s_ctx.part && (m.sub > s_ctx.sub || (m.sub == s_ctx.sub && m.block >= s_ctx.block))))
            break;
        ++i;
    }
    s_ctx.sub_first = i;
    while (i < s_ctx.msg_end) {
        const ChatMatch& m = s_find.matches.data[i];
        if (m.part != s_ctx.part || m.sub != s_ctx.sub || m.block != s_ctx.block) break;
        ++i;
    }
    s_ctx.sub_end = i;
    s_ctx.block_has_matches = s_ctx.sub_first < s_ctx.sub_end;
}

void chat_find_begin_msg(u32 msg_index, bool measure) {
    flush_active_border();
    const bool keep_measure = measure && s_ctx.measure_found;
    const f32 my0 = s_ctx.measure_y0, my1 = s_ctx.measure_y1;
    s_ctx = {};
    if (keep_measure) {
        s_ctx.measure_found = true;
        s_ctx.measure_y0 = my0;
        s_ctx.measure_y1 = my1;
    }
    if (!s_find.open || !s_find.matches.count) return;
    u32 first = 0, end = 0;
    chat_match_msg_range(s_find.matches.data, s_find.matches.count, msg_index, &first, &end);
    if (first >= end) return;
    if (measure && (s_find.current < (i32)first || s_find.current >= (i32)end)) return;
    s_ctx.active = true;
    s_ctx.measure = measure;
    s_ctx.msg = msg_index;
    s_ctx.msg_first = first;
    s_ctx.msg_end = end;
}

void chat_find_end_msg() {
    flush_active_border();
    s_ctx.active = false;
    s_ctx.block_has_matches = false;
}

void chat_find_scope(u32 part, u8 sub, u32 block) {
    if (!s_ctx.active) return;
    flush_active_border();
    s_ctx.part = part;
    s_ctx.sub = sub;
    s_ctx.block = block;
    s_ctx.run_off = 0;
    narrow_sub_range();
}

void chat_find_set_sub(u8 sub, u32 block) {
    if (!s_ctx.active) return;
    flush_active_border();
    s_ctx.sub = sub;
    s_ctx.block = block;
    s_ctx.run_off = 0;
    narrow_sub_range();
}

void chat_find_block(u32 block) {
    if (!s_ctx.active) return;
    flush_active_border();
    s_ctx.block = block;
    s_ctx.run_off = 0;
    narrow_sub_range();
}

void chat_find_run_offset(u32 off) {
    if (s_ctx.active) s_ctx.run_off = off;
}

void chat_find_measure_scope(f32 y0, f32 y1) {
    if (!s_ctx.active || !s_ctx.measure || !s_ctx.block_has_matches) return;
    if (s_find.current >= (i32)s_ctx.sub_first && s_find.current < (i32)s_ctx.sub_end)
        record_measure_y(y0, y1);
}

void chat_find_measure_sub_range(u8 sub_lo, u8 sub_hi, f32 y0, f32 y1) {
    if (!s_ctx.active || !s_ctx.measure) return;
    if (s_find.current < (i32)s_ctx.msg_first || s_find.current >= (i32)s_ctx.msg_end) return;
    const ChatMatch& m = s_find.matches.data[s_find.current];
    if (m.part == s_ctx.part && m.sub >= sub_lo && m.sub <= sub_hi)
        record_measure_y(y0, y1);
}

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

void chat_find_piece(const MdFlow* f, const MdRun* r, const char* run_b, const char* pb, const char* pe, f32 x) {
    if (!s_ctx.block_has_matches || pb >= pe) return;
    if (!s_ctx.measure && !f->dl) return;
    const u32 p0 = s_ctx.run_off + (u32)(pb - run_b);
    const u32 p1 = s_ctx.run_off + (u32)(pe - run_b);
    if (p0 >= p1) return;

    ImFontBaked* bk = nullptr;
    f32 space = 0.0f;
    for (u32 mi = s_ctx.sub_first; mi < s_ctx.sub_end; ++mi) {
        const ChatMatch& m = s_find.matches.data[mi];
        if (m.end <= p0) continue;
        if (m.start >= p1) break;
        const bool is_cur = ((i32)mi == s_find.current);
        if (s_ctx.measure) {
            if (is_cur) record_measure_y(f->y, f->y + f->line_h);
            continue;
        }
        if (!bk) {
            bk = r->font->GetFontBaked(r->size);
            space = bk->GetCharAdvance(' ');
        }
        const u32 ov0 = m.start > p0 ? m.start : p0;
        const u32 ov1 = m.end < p1 ? m.end : p1;
        f32 hx0 = advance_to(bk, space, pb, pb + (ov0 - p0), x);
        f32 hx1 = advance_to(bk, space, pb, pb + (ov1 - p0), x);
        // Bridge inline-code horizontal padding when a match spans into or out of a code span.
        if (r->bg) {
            const f32 code_pad = px(r->size * 0.22f);
            if (ov0 == p0 && ov0 > m.start) hx0 -= code_pad;
            if (ov1 == p1 && ov1 < m.end) hx1 += code_pad;
        }
        if (hx1 <= hx0) continue;
        const f32 y0 = f->y, y1 = f->y + f->line_h;
        const ImDrawFlags rflags = (ov0 == m.start && ov1 == m.end) ? ImDrawFlags_RoundAll :
                                   (ov0 == m.start) ? ImDrawFlags_RoundLeft :
                                   (ov1 == m.end) ? ImDrawFlags_RoundRight : ImDrawFlags_RoundNone;
        f->dl->AddRectFilled(ImVec2(hx0, y0), ImVec2(hx1, y1), match_fill_col(is_cur), 2.0f, rflags);
        if (is_cur) add_active_border(f->dl, hx0, y0, hx1, y1);
    }
}

void chat_find_line(ImDrawList* dl, ImFont* font, f32 size, ImVec2 text_pos, f32 max_x,
                    f32 row_y, f32 row_h, const char* s, u32 len) {
    if (!s_ctx.block_has_matches || !len) return;
    if (s_ctx.measure || !dl) {
        if (s_ctx.measure) chat_find_measure_scope(row_y, row_y + row_h);
        return;
    }
    ImFontBaked* bk = nullptr;
    f32 space = 0.0f;
    const f32 pad_v = px((row_h - size * 1.35f) * 0.5f);
    const f32 y0 = pad_v > 1.0f ? row_y + pad_v : row_y + 1.0f;
    const f32 y1 = pad_v > 1.0f ? row_y + row_h - pad_v : row_y + row_h - 1.0f;
    for (u32 mi = s_ctx.sub_first; mi < s_ctx.sub_end; ++mi) {
        const ChatMatch& m = s_find.matches.data[mi];
        if (m.start >= len) break;
        const u32 end = m.end < len ? m.end : len;
        if (end <= m.start) continue;
        if (!bk) {
            bk = font->GetFontBaked(size);
            space = bk->GetCharAdvance(' ');
        }
        const f32 hx0 = advance_to(bk, space, s, s + m.start, text_pos.x);
        if (hx0 >= max_x) continue;
        f32 hx1 = advance_to(bk, space, s, s + end, text_pos.x);
        if (hx1 > max_x) hx1 = max_x;
        if (hx1 <= hx0) continue;
        const bool is_cur = ((i32)mi == s_find.current);
        dl->AddRectFilled(ImVec2(hx0, y0), ImVec2(hx1, y1), match_fill_col(is_cur), 2.0f);
        if (is_cur) dl->AddRect(ImVec2(hx0, y0), ImVec2(hx1, y1), match_border_col(), 2.0f);
    }
}

// ---- Find bar UI -----------------------------------------------------------------------------------------

static bool pill_toggle(const char* id, const char* label, bool active, const char* tip, f32 h) {
    const ImGuiStyle& st = ImGui::GetStyle();
    const f32 tw = ImGui::CalcTextSize(label).x;
    const f32 w = floorf(tw + st.FramePadding.x * 1.8f);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    if (tip) theme_help(tip);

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

static int find_input_cb(ImGuiInputTextCallbackData* d) {
    if (d->EventFlag == ImGuiInputTextFlags_CallbackAlways && s_find.select_all_req) {
        s_find.select_all_req = false;
        d->SelectAll();
    }
    return 0;
}

f32 chat_find_height(f32) {
    if (!s_find.open) return 0.0f;
    return px(ImGui::GetFrameHeight() + chat_metrics().pad * 0.7f);
}

void chat_find_draw_bar(f32 w, f32 h) {
    if (!s_find.open) return;
    const ChatMetrics cm = chat_metrics();
    const ImGuiStyle& st = ImGui::GetStyle();
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const f32 round = px(cm.size * 0.4f);
    const bool active_in = s_find.input_id != 0 && ImGui::GetActiveID() == s_find.input_id;

    dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), col32(theme_is_dark() ? g_pal.container_high : g_pal.surface), round);
    dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h),
                col32(active_in ? theme_mix(g_pal.outline_variant, g_pal.primary, 0.7f)
                                : theme_mix(g_pal.outline_variant, g_pal.outline, 0.25f)),
                round, active_in ? 1.5f : 1.0f);

    const f32 btn_h = px(ImGui::GetFrameHeight());
    const f32 ry = p0.y + px((h - btn_h) * 0.5f);
    const f32 gap = px(st.ItemSpacing.x * 0.45f);
    const f32 pad_x = px(cm.pad * 0.65f);

    // Intercept Enter / Shift+Enter and Esc while the Find input is active so InputText keeps focus on Enter
    // and never reverts s_find.buf on Escape.
    bool close_now = false;
    bool step_now = false, step_fwd = true;
    if (active_in && !io.KeyCtrl && !io.KeyAlt) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::SetKeyOwner(ImGuiKey_Escape, ImGui::GetID("##chat_find_keys"), ImGuiInputFlags_LockThisFrame);
            close_now = true;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Enter, true) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, true)) {
            ImGui::SetKeyOwner(ImGuiKey_Enter, ImGui::GetID("##chat_find_keys"), ImGuiInputFlags_LockThisFrame);
            ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, ImGui::GetID("##chat_find_keys"), ImGuiInputFlags_LockThisFrame);
            step_now = true;
            step_fwd = !io.KeyShift;
        }
    }

    // Ensure count string is up to date before sizing the right-hand controls.
    chat_find_sync(chat_transcript(), chat_live(), s_find.last_vis_msg);
    if (step_now) step_match(step_fwd);

    const f32 case_w = floorf(ImGui::CalcTextSize("Aa").x + st.FramePadding.x * 1.8f);
    const f32 word_w = floorf(ImGui::CalcTextSize("ab").x + st.FramePadding.x * 1.8f);
    const f32 div_w = px(cm.pad * 0.6f);
    const f32 right_btns_w = case_w + gap + word_w + div_w + btn_h + gap + btn_h + gap + btn_h;

    char count_str[32];
    bool no_res = false;
    if (!s_find.buf[0]) {
        count_str[0] = 0;
    } else if (s_find.matches.count > 0) {
        snprintf(count_str, sizeof(count_str), "%d of %u", s_find.current >= 0 ? s_find.current + 1 : 0, s_find.matches.count);
    } else {
        str_copy(count_str, sizeof(count_str), "No results");
        no_res = true;
    }
    const f32 count_w = count_str[0] ? floorf(text_width(g_fonts.regular, cm.small, count_str, nullptr) + cm.pad * 0.8f) : 0.0f;

    // Leading search icon.
    const f32 icon_x = p0.x + pad_x + px(cm.size * 0.5f);
    ui_icon(dl, ImVec2(icon_x, p0.y + h * 0.5f), ICON_SEARCH, px(cm.size * 0.92f),
            col32(active_in ? g_pal.primary : g_pal.on_surface_variant));
    const f32 in_x = p0.x + pad_x + px(cm.size * 1.35f);
    const f32 right_x = p0.x + w - pad_x - right_btns_w;
    f32 in_w = right_x - count_w - in_x;
    if (in_w < px(cm.size * 4.0f)) in_w = px(cm.size * 4.0f);

    ImGui::SetCursorScreenPos(ImVec2(in_x, ry));
    ImGui::SetNextItemWidth(in_w);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    if (s_find.focus_req) {
        ImGui::SetKeyboardFocusHere();
        s_find.focus_req = false;
    }
    ImGui::InputTextWithHint("##chat_find_in", "Find in conversation", s_find.buf, sizeof(s_find.buf),
                             ImGuiInputTextFlags_CallbackAlways, find_input_cb);
    s_find.input_id = ImGui::GetItemID();
    const bool edited = ImGui::IsItemEdited();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);

    if (edited) {
        s_find.index_sig = 0;
        if (!s_find.buf[0]) s_find.has_anchor = false;
        chat_find_sync(chat_transcript(), chat_live(), s_find.last_vis_msg);
        if (s_find.matches.count > 0) s_find.scroll_req = SCROLL_NEAREST;
        // Recompute count string immediately when edited this frame.
        no_res = false;
        if (!s_find.buf[0]) count_str[0] = 0;
        else if (s_find.matches.count > 0)
            snprintf(count_str, sizeof(count_str), "%d of %u", s_find.current >= 0 ? s_find.current + 1 : 0, s_find.matches.count);
        else {
            str_copy(count_str, sizeof(count_str), "No results");
            no_res = true;
        }
    }

    if (count_str[0]) {
        const f32 cw = text_width(g_fonts.regular, cm.small, count_str, nullptr);
        const f32 cx = right_x - cw - px(cm.pad * 0.5f);
        if (cx > in_x + px(cm.size * 2.0f))
            dl->AddText(g_fonts.regular, cm.small, ImVec2(cx, p0.y + px((h - cm.small) * 0.5f)),
                        col32(no_res ? g_pal.error : g_pal.on_surface_variant), count_str);
    }

    f32 bx = right_x;
    ImGui::SetCursorScreenPos(ImVec2(bx, ry));
    if (pill_toggle("##cf_case", "Aa", s_find.case_sensitive, "Match case", btn_h)) {
        s_find.case_sensitive = !s_find.case_sensitive;
        s_find.index_sig = 0;
        chat_find_sync(chat_transcript(), chat_live(), s_find.last_vis_msg);
        if (s_find.matches.count > 0) s_find.scroll_req = SCROLL_NEAREST;
    }
    bx += case_w + gap;

    ImGui::SetCursorScreenPos(ImVec2(bx, ry));
    if (pill_toggle("##cf_word", "ab", s_find.whole_word, "Match whole word", btn_h)) {
        s_find.whole_word = !s_find.whole_word;
        s_find.index_sig = 0;
        chat_find_sync(chat_transcript(), chat_live(), s_find.last_vis_msg);
        if (s_find.matches.count > 0) s_find.scroll_req = SCROLL_NEAREST;
    }
    bx += word_w;

    const f32 div_x = floorf(bx + div_w * 0.5f);
    dl->AddLine(ImVec2(div_x, ry + px(btn_h * 0.18f)), ImVec2(div_x, ry + btn_h - px(btn_h * 0.18f)),
                col32(g_pal.outline_variant));
    bx += div_w;

    const bool has_matches = s_find.matches.count > 0;
    ImGui::SetCursorScreenPos(ImVec2(bx, ry));
    if (ui_icon_button("##cf_prev", ICON_CHEVRON_UP, "Previous match (Shift+Enter / Shift+F3)", btn_h, false, has_matches))
        step_match(false);
    bx += btn_h + gap;

    ImGui::SetCursorScreenPos(ImVec2(bx, ry));
    if (ui_icon_button("##cf_next", ICON_CHEVRON_DOWN, "Next match (Enter / F3)", btn_h, false, has_matches))
        step_match(true);
    bx += btn_h + gap;

    ImGui::SetCursorScreenPos(ImVec2(bx, ry));
    if (ui_icon_button("##cf_close", ICON_CLOSE, "Close (Esc)", btn_h))
        close_now = true;

    if (close_now) chat_find_close_bar();

    ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + h + st.ItemSpacing.y));
    ImGui::Dummy(ImVec2(0, 0));
}
